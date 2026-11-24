# Native IM platform support

This component owns the native Telegram, QQ and Feishu backends and common attachment handling for
the network IM backends. It
does not depend on Lua or the capability registry. Platform connections are
migrated into this component in subsequent batches; Local/Web is a separate
`claw_im_local` component so local UI does not pull in network protocols.

`claw_im_attachment_guess_extension` copies a dot plus at most seven alphanumeric
characters into `CLAW_IM_ATTACHMENT_EXT_BYTES` bytes. Filename and URL queries or
fragments never become part of a filesystem name. Unknown extensions fall back to
the MIME mapping or `.bin`. `normalize_url` converts protocol-relative URLs to
HTTPS and validates HTTP(S) authority syntax; insufficient space fails instead of
truncating the URL.

`build_saved_paths` accepts a host-configured DATA root, platform/kind names and
remote chat/message IDs. Full 64-bit hashes form the chat directory and message
basename, so path separators, dot components, long IDs and sanitization collisions
cannot change the destination directory. Hashes are filename identifiers, not an
authentication primitive. New files use this layout; existing attachment files
and saved references are not moved. Original filenames remain in metadata only.
Paths follow the firmware's FAT filesystem rules and must remain under DATA.

`claw_im_attachment_download` defaults to 2 MiB, accepts an explicit limit up to 16 MiB,
limits headers to 8 KiB, and rejects redirects. It checks a 30-second deadline at SDK events, uses at most 2 seconds per socket wait, and a borrowed caller cancellation/deadline
context. Callback failures close the transport and remain sticky even if the SDK ignores their return values. Only a
nonempty, complete 2xx response can commit. It does not retry network requests or
log signed URLs, tokens, or response bodies. DNS/SDK blocking sections still obey
their own platform timeout behavior.

`save_buffer_to_file` accepts at most 16 MiB and checks cancellation between 4 KiB
writes. Both APIs exclusively create a temporary file in the destination's parent,
flush/fsync/close it, check cancellation, and rename it into place. Failed writes,
downloads, cancellation or rename preserve the previous destination; temporary
files owned by the call are removed. A filesystem that refuses replacement rename
returns an error rather than deleting an existing file first. This is not a claim
of power-loss atomicity on every SD card. Callers serialize writes when ordering
to the same destination matters.

`build_payload_json` returns one malloc-owned complete metadata object through its
output parameter, or an explicit invalid-argument, size-limit or allocation error.
Every JSON allocation is checked; escaped metadata must fit within 64 KiB.
`saved_at_ms` is an exact decimal string; bounded `size_bytes` is a number. A source
key cannot overwrite a standard field. The caller releases the returned string.

`test_host/platform/run_tests.py` uses real file operations, Gateway controls, cJSON and
attachment code under ASan/UBSan; only HTTP, time/random and the DATA mount are
host doubles. The URL policy shared with Lua HTTP/MCP lives in `claw_utils`.

## Telegram

`claw_im_tg_create` copies credentials and attachment configuration, registers a
private `telegram` backend, and returns a stopped object. `start` owns one poll
worker and an optional attachment worker with an eight-item queue. The Gateway
must outlive this object. `stop(timeout_ms)` disables admission, signals
cooperative cancellation, and drains Gateway calls and both workers within one
wait budget. Timeout preserves the object for retry; it cannot restart, change
credentials or be deleted until a successful stop. Host lifecycle calls are
serialized with a nonblocking instance mutex; callback self-stop is rejected.
`set_token` requires a drained object. Unchanged tokens retain the update offset;
changed credentials reset it. No state or SDK handle is process-global.

Private `im_http` request objects own the SDK handle and buffers. JSON and streamed
uploads share response/error handling, and streamed writes must exactly match the
declared content length before reading a response. No platform can append after
response processing begins.

JSON requests have a 128 KiB response cap, 8 KiB application header cap, a
30-second cooperative deadline and at most 2 seconds per socket wait. The shared
native JSON parser validates UTF-8, rejects NUL/trailing content, and bounds depth
and tokens before allocating a tree. Both complete HTTP success and Telegram
`ok:true`/`result` are required. Long polling requests one second with at most
16 updates per response. SDK callbacks and upload chunks are cancellation
checkpoints: DNS, SDK header assembly and other blocking platform operations
cannot be preempted by these checks. A stop timeout preserves resources until
they exit. These are not hard real-time deadlines.

Text is split into at most 4,096-byte UTF-8 chunks, sharing the caller's deadline
and a 120-second send deadline. The first failed chunk ends the send; earlier
chunks may already have been delivered and are never automatically retried.
Media streams at most 16 MiB from a regular file using a 2 KiB heap buffer,
validates multipart fields, and accepts captions up to 1,024 bytes. A complete
bounded response body is read after upload; HTTP 200 alone is insufficient.
The model reaches these operations through `im`, with no direct platform tools.

Poll admission failures retain the current update offset for retry; malformed or
unsupported messages are skipped. Accepted attachments are copied into the
bounded queue, downloaded to DATA, and published only after complete file commit.
The queue is volatile: stopping discards unstarted jobs and download failures are
reported in logs without replay. This does not promise exactly-once delivery.
Numeric remote IDs must be finite, integral and exactly representable in JSON's
safe integer range before conversion to decimal strings. Ingress and saved-file
timestamps use the host wall clock. Existing saved attachment references remain
valid.

`test_host/platform/run_telegram_tests.py` exercises production workers, Gateway, protocol
code and files with pthread/HTTP doubles under ASan/UBSan. It covers instance
isolation, partial start failure, timeout/retry, callback reentry, response bounds,
UTF-8 chunking, allocation failures, multipart business errors, large IDs and
inbound retry/attachment publication. It does not contact Telegram or run hardware.

## QQ

`claw_im_qq_create/start/stop/delete` follows the same Gateway ownership contract.
The host copies credentials, the DATA root and message type (0 text or 2
markdown). `set_credentials` requires successful stop/drain and resets token and
dedup state when credentials change. Old enablement choices remain honored by the
application until the offline configuration migration removes the old whitelist.

The connection worker exclusively owns its SDK client and connection-local
protocol/assembly state. The host never races it by stopping the SDK handle.
SDK destroy joins its event task before freeing callback context; host stop can
time out and retain the backend while this happens. Token refresh uses a separate
instance mutex and produces copied Authorization headers. Rejected tokens cause
a refresh on a later operation; failed outgoing messages are never retried.

The event thread bounds complete WebSocket messages to 64 KiB, validates chunk
offsets/lengths and handles continuation frames. HELLO/heartbeat/reconnect control
messages are handled without waiting behind downloads; one missed heartbeat ACK
causes reconnect. An eight-frame queue hands business messages to the ingress
worker. Malformed, oversized or unqueueable frames trigger reconnect rather than
unchecked copies. Inbound admission is volatile and does not promise replay or
exactly-once delivery; stop discards queued work. Up to 16 attachments per message
are processed. Their filenames include a per-message ordinal so successive
attachments cannot overwrite an already published file reference. Existing files
are preserved. Chat IDs fail explicitly if they exceed Gateway limits. QQ message
IDs (about 117 bytes) exceed the 95-byte limit, so longer IDs are replaced by a
stable `qq-<fnv1a64>` digest used for events, deduplication and attachment keys.

QQ text uses 1,500-byte UTF-8 chunks and stops on the first error. Media uploads
encode 3 KiB file chunks to Base64 and send them directly as one JSON request,
using a fixed encode buffer of about 7 KiB rather than whole-file binary/Base64/JSON
copies. Files are regular, nonempty and at most 16 MiB; caller deadlines and stop
flags are checked between chunks. The following message is sent only after a
complete successful upload with `file_info`; a send response also requires a
nonempty string `id`. Captions including the file-name label are limited to 1,500
bytes before uploading. JSON responses share the native HTTP limits above.

`test_host/platform/run_qq_tests.py` uses the SDK's actual Base64 implementation and real
files/Gateway/native worker code with HTTP/WebSocket/FreeRTOS doubles under
ASan/UBSan. It exercises simultaneous token refresh and sending, instance
isolation, SDK ownership and delayed destroy, worker/start failures, continuation
and malformed frames, invalid token responses, 40 KiB messages, allocation
failures, streamed upload byte integrity with bounded native allocations,
cancellation, deduplication and distinct paths for multiple attachments. It does
not connect to QQ or execute on hardware.

## Feishu wire codec

`claw_im_feishu_frame` is an owned, immutable protobuf frame. Creation copies and
validates a complete message up to 64 KiB; its payload view lives until deletion.
The four required fields retain exact 64-bit sequence/log IDs and checked signed
32-bit service/method values. There are at most 16 unique headers, with keys up to
31 and values up to 255 UTF-8 bytes. Invalid tags, overflowing varints/lengths,
wrong wire types, duplicate singular fields, invalid strings, and excessive
headers fail instead of being truncated or partially accepted. Unknown fields
with wire types 0/1/2/5 are skipped with bounds checks; groups are unsupported.

Response encoding replaces the payload and preserves all other wire bytes,
including optional/unknown correlation fields. Both responses and ping frames
use exact-size caller-owned allocations; there is no 1 KiB output scratch limit
or large frame structure on the task stack. The private codec has no transport or
capability dependencies. Its header lives under `src/` and is consumed only by
the native provider and protocol tests.

`test_host/platform/run_feishu_frame_tests.py` runs the actual codec under ASan/UBSan with
allocation fault injection, explicit malformed-wire cases, 60 KiB payloads,
independent golden wire bytes, and 20,000 deterministic mutations. Protocol field
numbers follow the [official Feishu SDK frame definition](https://github.com/larksuite/oapi-sdk-go/blob/v3_main/ws/pbbp2.pb.go).

## Feishu HTTP service

The private `claw_im_feishu_api` object owns copied immutable credentials and a token cache protected
by an instance mutex. It has no connection task, Lua state or capability registry.
The host supplies a borrowed stop callback, and must quiesce all API calls before
replacing/deleting the object. Request callers receive a private authorization
header copy; concurrent token misses share one refresh. Failed or invalid tokens
invalidate future operations without replaying the failed send. Binary resource
HTTP 400/401 also invalidates the next operation's token cache.

JSON requests use `im_http` limits and complete-response checks. A send requires
both `code:0` and a nonempty string `data.message_id`. Cards are selected locally
for up to 6,000 bytes of Markdown and 8,192 bytes of serialized card content;
otherwise text uses 1,800-byte UTF-8 chunks. An attempted card request never falls
back to another send on a network/business error. Text, upload, media message and
optional caption share a 120-second cooperative operation deadline, and stop at
the first error. Each HTTP exchange keeps its own maximum 30-second cooperative
limit. Remote partial success remains possible and is returned as an error.

Media uploads read an already-open regular file, capped at 16 MiB, with a 2 KiB
heap buffer. Multipart fields reject filename delimiters/control bytes; file size
changes fail explicitly. The response is fully read and its media key validated
before sending a media message. Resource IDs are bounded and URL-escaped into a
fixed HTTPS endpoint. Downloads use the common attachment API with an optional
bounded Authorization header; it refuses cleartext authorization and redirects.
The result retains the HTTP status even on failure, but returns bytes/MIME only
on success. MIME is bounded and stripped of parameters, never silently truncated.

The Feishu inbound worker downloads to a separate staging name, computes a
safe final extension from the response, then renames into place. Failed transfers
preserve existing final files. The resource key participates in the filename hash
so images in one rich-text post cannot overwrite each other. Files and metadata
use wall-clock saved timestamps. A failed download is reported as an error; it does not publish JSON metadata as
a successfully saved image/file.

`test_host/platform/run_feishu_api_tests.py` uses real token synchronization, cJSON,
HTTP ownership and files with HTTP/RTOS doubles under ASan/UBSan. It covers eight
concurrent token misses, separate client instances, full-response validation,
non-replay of failed cards/chunks, roughly 200 KiB streamed multipart integrity,
per-allocation failure cleanup, cancellation and atomic download preservation.
It does not contact Feishu or claim device-level validation.


## Feishu backend

`claw_im_feishu_create` owns the HTTP service, a stopped Gateway registration,
immutable attachment settings and two workers. `CLAW_IM_FEISHU` enables the
native provider. Credentials can change only after a successful stop; changing
credentials creates a fresh HTTP token cache and clears this instance's recent
message cache. Gateway and host callback lifetimes must outlive the provider.
Lifecycle calls use a nonblocking instance mutex. Stop disables admission,
signals cancellation and drains Gateway calls and workers with one timeout
budget. Partial starts and stop timeouts preserve resources until a later stop
succeeds; no external task deletion or concurrent SDK destroy is used.

Only the connection worker creates, starts, writes and destroys its WebSocket
client. The SDK event task assembles binary/continuation fragments with exact
offset, length and 64 KiB bounds, then queues owned frames. The connection worker
handles ping/pong, acknowledgements and application-level parts independently of
attachment downloads or slow inbound callbacks. Missing pong or invalid framing
reconnects. Endpoint URLs must be valid WSS with an exact nonnegative `service_id`;
heartbeat/retry/nonce values are validated before conversion to milliseconds.

Application split messages support up to 16 parts, including out-of-order and
identical repeated parts. Each connection holds at most two incomplete messages,
64 KiB each, with a five-second inactivity expiry. Conflicting duplicates or
metadata fail. A completed JSON event is acknowledged with 200 only after local
volatile queue admission; admission/JSON errors receive 500. Both frame and
business queues contain at most eight items. Disconnect releases partial frames;
stop discards queued unstarted work. This does not promise durable or exactly-once
delivery. A worker-owned 64-entry chat/message hash cache suppresses recent
redelivery; partially failed effects are not automatically replayed.

Rich text is fully converted before publishing or downloading. Titles, styling,
links, mentions, code blocks and image/file references preserve the existing
Markdown representation. Output is capped at 64 KiB; at most 16 distinct
attachments are collected without side effects during parsing. Text is published
before attachments, which use the native atomic download path. Inbound IDs and
filenames are validated instead of silently truncated. The provider exports no
standalone model tools; Lua callers use `im` through the Gateway.

`test_host/platform/run_feishu_backend_tests.py` exercises real native workers, Gateway,
codec, formatting and files with an independent SDK event-thread double. ASan/
UBSan covers partial start failure, lifecycle/allocation errors, two independent
instances, callback self-stop, delayed SDK destruction, stop timeout/retry,
SDK/WebSocket/platform fragmentation, duplicate messages, multi-image posts,
queue pressure, continuing heartbeats during a slow callback, and formatting
failure before effects. The HTTP fixture is shared with the HTTP service tests;
no platform credentials are used or real Feishu messages sent.

## WeChat streaming cipher

The native cipher object preserves the existing AES-128-ECB/PKCS#7 wire format,
accepts arbitrarily split input, and emits at most 1 KiB per sink call. Its bounded
state does not grow with the file. Plaintext is limited to 16 MiB; ciphertext may
include one additional padding block. Decryption retains the final block until
padding is checked. A caller must discard all partial output after any error and
commit a staged file only after successful finish. This is a single-caller object;
the sink must not reenter it. Cancellation/deadline checks surround output and
block processing, and deletion wipes the copied key/context and buffered data.

Key decoding accepts exact 32-byte hex or canonical Base64 of 16 raw bytes /
32 hex bytes, without treating decoded hex as a NUL-terminated string. Native upload/download owners now bind the cipher to HTTP and atomic file
sinks; the backend never keeps whole plaintext/ciphertext media buffers.

`test_host/platform/run_wechat_cipher_tests.py` checks production chunking, padding, bounds,
key decoding, cancellation, allocation/crypto/sink failures under ASan/UBSan. The
host AES driver uses OpenSSL, compared with a separate padded reference and a
known AES block vector; Base64 uses the actual IDF source. This does not exercise
the ESP hardware AES peripheral or WeChat servers.

## WeChat HTTP transport

`claw_im_wechat_http` owns one HTTPS request, accepts bounded streamed writes, and
checks complete 2xx responses. It rejects redirects, limits application request/
response headers to 8 KiB, and accepts one bounded `x-encrypted-param` header.
Responses default to 128 KiB; an explicit binary limit can reach 16 MiB plus one
AES padding block. An optional sink receives at most 2 KiB per call, avoiding
response-sized allocations. Collected bodies and the encrypted parameter transfer
to the caller only after success. Failed transfers leave those outputs empty.

The default request deadline is 30 seconds (maximum 60). Normal socket waits are
at most two seconds; explicit long polling permits a socket wait up to the request
and parent deadlines. A server that holds a long poll does not get repeatedly
disconnected after two seconds. This also means cooperative stop may wait for that
SDK call to return: callers must retain the owner after a stop timeout. SDK event
errors actively close the socket because IDF ignores their return values. Headers,
write chunks, read calls and sink calls check cancellation/deadlines.

The native WeChat services use this transport and bounded JSON parsing. They
reject empty JSON API replies, malformed error-code values and excessive server
long-poll timeouts without logging signed URLs or complete error bodies. Both
media directions use the native file/cipher owners below; QR has a separate owner.

`test_host/platform/run_wechat_http_tests.py` uses production HTTP state/controls and SDK
doubles under ASan/UBSan. It checks partial writes, prefetched response bytes,
chunked trailers, approximately 200 KiB binary transfers, response/header limits,
allocation/sink/SDK failures, cancellation and long-poll/parent timeout settings.
The shared JSON HTTP reader also accepts a final zero-byte read when trailers
complete the response. Telegram, QQ and Feishu HTTP regressions cover that shared
reader change. No platform server is contacted by these tests.

## WeChat file upload

The upload object owns one regular-file descriptor, generated AES/file keys and
protocol metadata. It scans the file for the required MD5 using a 2 KiB buffer,
then keeps that descriptor through `getuploadurl` negotiation. The second scan
feeds the cipher directly into the HTTP writer, with no whole plaintext, padded
plaintext or ciphertext allocation. It checks file size before sending and
compares the second digest before finishing the body. A short read, growth or
changed contents fails the attempt; previously sent bytes are not retried.

Files are limited to 16 MiB (including valid empty plaintext), with one additional
AES padding block on the wire. The object shares the caller's cancellation and
the earlier of the caller's deadline or 120 seconds from creation. `send` is
single-use. Only a complete 2xx response with `x-encrypted-param` succeeds; its
optional body is bounded to 128 KiB and discarded in chunks. Deletion releases
the descriptor/HTTP/cipher owners and wipes stored key/buffer state. A successful
upload is followed by the existing explicit image-message request; upload alone
does not imply the chat message was delivered.

`test_host/platform/run_wechat_upload_tests.py` uses actual file descriptors, HTTP owner,
cipher and IDF Base64 with OpenSSL hardware/ROM doubles. ASan/UBSan covers exact
MD5/ciphertext for empty, block-boundary and approximately 200 KiB files, partial
reads/writes, allocation and read failures, nonregular/oversized files, file
mutation, cancellation/deadlines and response validation. The fixture verifies
descriptor cleanup and a largest individual native allocation below 8 KiB even
with a nonempty CDN response. This is not a real WeChat or device-AES test.

## WeChat file download

Downloads feed bounded HTTP chunks through optional decryption into an exclusive
DATA temporary file. Only a complete HTTP response and successful cipher finish
allow flush/fsync/close/rename. Plaintext defaults to 2 MiB, with a 16 MiB maximum;
the wire allowance separately includes one AES padding block. Empty wire data,
bad padding, limits, cancellation and write failures preserve the old destination
and remove the owned temporary file. A transport failure may try one supplied
fallback URL under the same 30-second deadline; file/cipher/limit failures do not
retry. Neither direction holds complete plaintext or ciphertext in memory.

The common `save_stream` helper owns the staging file and gives a synchronous
producer a borrowed writer. Writer errors remain sticky even if the producer
ignores them. The existing buffer-save helper uses the same path. Producers must
not retain or concurrently call the writer after returning.

WeChat attachment paths include the message item ordinal; separate attachments
from one message no longer overwrite each other. Metadata keeps the original
message ID, uses wall-clock timestamps and is published only after file commit.
Malformed keys fail explicitly. The adapter admits at most 16 media items per
message and stops processing on the first attachment failure.

`test_host/platform/run_wechat_download_tests.py` covers actual files, writer, HTTP owner,
cipher and SDK Base64 under ASan/UBSan with SDK/OpenSSL doubles: unaligned chunks,
empty plaintext, block boundaries, approximately 200 KiB encrypted and plain
files, bad padding, truncation, incomplete/status errors, fallback, one shared
deadline, cancellation, allocation/AES failures and path/size limits. It verifies
old-file preservation, temporary cleanup and largest individual native allocation
below 8 KiB. The common attachment suite separately covers filesystem failure and
atomic replacement behavior. Real provider/device behavior remains unverified.

## WeChat message API

The native API object copies immutable token, API/CDN bases and client headers.
It accepts HTTPS bases without query/fragment and never follows redirects. Polling
and sending use independent request objects, so they can run concurrently. The
host must quiesce calls before deleting the object. Parent and owner cancellation
flow through requests, media IO and message chunks. A send has one 120-second
budget across all chunks, negotiation, upload, image message and caption.

Text is validated as UTF-8 before effects, bounded to 64 KiB and split at UTF-8
boundaries into at most 4,000-byte chunks. The first failed chunk stops the send;
previous chunks are not replayed. Chat IDs are bounded to the Gateway limit; an
optional copied chat context may contain at most 2 KiB. Image negotiation checks
every JSON allocation and validates the upload URL before sending bytes. Caption
is sent after a successful image message, with the same control/deadline. Later
failures can still leave an uploaded file or a delivered image; no automatic
whole-operation retry is performed.

API replies require a complete nonempty JSON object. Present ret/errcode/code
fields must be unique numeric zero values. The bounded JSON parser's UTF-8 check
is also exposed for preflight native text validation. Poll cursors are limited to
4 KiB; a poll defaults to a 35-second server wait plus five seconds of request
budget, capped at 60 seconds. Cursor advancement belongs to the backend owner.

This API and its HTTP, cipher, upload and download headers are private to this
component's `src/`. Hosts own the public messaging and QR lifecycle objects;
message sends go through the Gateway.

`test_host/platform/run_wechat_api_tests.py` checks actual protocol/HTTP/media/cipher/JSON
code with SDK/OpenSSL doubles under ASan/UBSan: 40 KiB UTF-8 chunking, first-error
stop, malformed/duplicate codes, allocation failures, immutable credential
copies and concurrent poll/send, query/upload/image/caption ordering and errors,
parent cancellation and one shared 120-second budget across a longer send.
It neither connects to WeChat nor verifies device crypto hardware.

## WeChat QR login

`claw_im_wechat_qr` owns an independent asynchronous login worker and copied
configuration. The application owns it separately from messaging so an unconfigured
or disabled message backend can still log in. Start returns a `starting` status;
the UI polls status and explicitly saves confirmed credentials through its normal
configuration form. QR GET requests omit bot-token authorization headers.

Each forced start/cancel advances the generation. Network calls run outside the
status mutex and late replies cannot publish into a newer login. Status strings,
IDs, QR content and credentials are checked for type, uniqueness, UTF-8 and bounds;
invalid values fail rather than truncate. Only valid HTTPS bases are accepted.
A code lasts at most five minutes, with three codes and four redirects per code;
a single 35-second status timeout does not expire the code. Stop is terminal,
shares one deadline across lock/drain waits, and retains a blocked SDK request on
timeout for a later stop retry. Delete requires drained workers and quiesced host
callers. No credentials are persisted by this service.

`python3 test_host/platform/run_wechat_qr_tests.py` exercises the real worker, protocol and
HTTP owners under ASan/UBSan with pthread/SDK doubles: force/cancel generations,
late responses, idempotent start, task/allocation failures, timeout retention,
redirects, expiry limits, malformed credentials, authorization omission and two
independent instances. It does not contact the WeChat service.


## Native WeChat backend

`claw_im_wechat` owns a Gateway registration, immutable API client, separate poll
and inbound workers, an eight-message queue, deduplication and chat context.
`CLAW_IM_WECHAT` enables it directly; no IM capability component remains.
Create registers a stopped backend. Start requires credentials; a partial start
must be drained before retry. Stop disables Gateway admission, cancels requests
and waits for leases/workers within one timeout. Timeout retains the owner and
blocks reconfiguration/deletion. API clients change only after successful drain;
unchanged settings preserve cursor/context, changed settings clear them. QR login
continues independently when messaging is disabled or credentials change.

Each reply contains at most 32 messages; each message has at most 64 items and 16
attachments. The complete message is validated before admission/effects. Text is
assembled without truncation up to 64 KiB; strings preserve message IDs exactly.
The API parser recovers unquoted uint64 `message_id` values from the original
JSON tokens as decimal strings before admission, including values above 2^53−1.
Already-parsed numeric IDs without wire tokens must still be nonnegative integers
no greater than 2^53−1, since lost double precision cannot be recovered.
Selected fields reject duplicates, wrong types, malformed UTF-8 and excess length.
Media URL/key/filename validation occurs before any text is published. URLs are
HTTPS, encrypted download parameters at most 512 bytes, filenames at most 255.

The poll cursor advances only after the valid messages are admitted. A full queue
is retried in 50 ms slices for up to 1 s so redelivered duplicates can drain while
the inbound worker runs. Allocation failure or a queue that stays full retains the cursor,
allowing redelivery; malformed messages are logged
and skipped with an error name and field path so a bad item does not block all
later updates. Logs do not include message bodies or context tokens. The inbound
worker keeps 64 recent chat/message hashes. It records a message before effects, publishes
text before attachments and stops at the first effect error; it does not replay
partial sends/downloads. Admission is volatile, not a durable delivery guarantee:
stopping discards unstarted queued messages. Attachment filenames include item
ordinals; metadata retains the original ID and wall-clock time.

Chat state has 32 entries, individual context tokens up to 2 KiB and a 16 KiB total
allocation quota. FIFO eviction frees old contexts; outbound operations copy a
context under the chat mutex and release that mutex before IO. Five consecutive
`agent_stage` messages are followed by one suppression notice; further stages are
suppressed until a normal message resets that chat's counter.

`test_host/platform/run_wechat_backend_tests.py` uses actual owner tasks, parsing, Gateway,
cache and atomic file helpers with protocol-call/RTOS doubles under ASan/UBSan.
It covers creation/task failures, stop timeout and retry, self-stop rejection,
credential changes, two instances, context quota/snapshots, stage suppression,
64 KiB text, exact wire uint64 IDs (including adjacent IDs and UINT64_MAX),
invalid fields, ID recovery allocation failures, large-ID deduplication/context,
queue-full cursor retention/redelivery, and polling during a blocked attachment
operation. Protocol, HTTP, QR and cipher/file
suites cover the underlying implementations separately; no provider is contacted.
