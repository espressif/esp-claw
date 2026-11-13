# Native IM platform support

This component owns the native Telegram and QQ backends and common attachment handling for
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

`test_host/run_tests.py` uses real file operations, Gateway controls, cJSON and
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

`test_host/run_telegram_tests.py` exercises production workers, Gateway, protocol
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
are preserved. Message IDs and chat IDs fail explicitly if they exceed Gateway
limits.

QQ text uses 1,500-byte UTF-8 chunks and stops on the first error. Media uploads
encode 3 KiB file chunks to Base64 and send them directly as one JSON request,
using a fixed encode buffer of about 7 KiB rather than whole-file binary/Base64/JSON
copies. Files are regular, nonempty and at most 16 MiB; caller deadlines and stop
flags are checked between chunks. The following message is sent only after a
complete successful upload with `file_info`; a send response also requires a
nonempty string `id`. Captions including the file-name label are limited to 1,500
bytes before uploading. JSON responses share the native HTTP limits above.

`test_host/run_qq_tests.py` uses the SDK's actual Base64 implementation and real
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
or large frame structure on the task stack. The codec has no transport or
capability dependencies. It currently serves the transitional Feishu backend;
connection ownership, WebSocket continuation and application-level split-message
handling are migrated with the native Feishu service.

`test_host/run_feishu_frame_tests.py` runs the actual codec under ASan/UBSan with
allocation fault injection, explicit malformed-wire cases, 60 KiB payloads,
independent golden wire bytes, and 20,000 deterministic mutations. Protocol field
numbers follow the [official Feishu SDK frame definition](https://github.com/larksuite/oapi-sdk-go/blob/v3_main/ws/pbbp2.pb.go).

## Feishu HTTP service

`claw_im_feishu_api` owns copied immutable credentials and a token cache protected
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

The transitional Feishu caller downloads to a separate staging name, computes a
safe final extension from the response, then renames into place. Failed transfers
preserve existing final files. The resource key participates in the filename hash
so images in one rich-text post cannot overwrite each other. Files and metadata
use wall-clock saved timestamps. Connection lifetime and inbound formatting are
still migrated in the next native-backend batch.

`test_host/run_feishu_api_tests.py` uses real token synchronization, cJSON,
HTTP ownership and files with HTTP/RTOS doubles under ASan/UBSan. It covers eight
concurrent token misses, separate client instances, full-response validation,
non-replay of failed cards/chunks, roughly 200 KiB streamed multipart integrity,
per-allocation failure cleanup, cancellation and atomic download preservation.
It does not contact Feishu or claim device-level validation.
