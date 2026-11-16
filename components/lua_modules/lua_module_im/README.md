# im — messages and chat sessions

`im` calls the host's IM Gateway and chat-binding service. Backend connections and
Agent sessions remain alive after the calling Lua VM exits. The module owns no
network connection and does not retain a Lua callback.

```lua
local im = require("im")
local sent, err = im.send_message {message = "任务已完成"}
if not sent then return nil, err end
return sent
```

`send_message{message, channel?, chat_id?, message_id?, event_type?, link_url?, link_label?}`
returns `{status="accepted", channel=..., chat_id=...}`. Omitted targets come from
the immutable host context. Model and MCP jobs can only use that exact channel/chat
pair; an explicit target cannot grant access to another chat. Router, console and
service jobs may specify another target.

`send_image{path, caption?, channel?, chat_id?}` and `send_file{...}` return the same
receipt. Paths must be absolute readable SYSTEM/DATA paths. Another model/MCP
session's result files are inaccessible. A backend without the requested media
operation returns `nil, {code="unsupported", message=...}`. Local/Web backends
currently expose text only.

Inputs are UTF-8 without embedded NULs. Message/caption limits are 64 KiB; channel
15 bytes; chat/message IDs 95 bytes; event type 31 bytes; path 255 bytes; link URL
1023 bytes; link label 127 bytes. Unknown options, wrong types and oversized input
raise Lua argument errors before dispatch. Native operational failures return
`nil, {code, message}` (`forbidden`, `not_found`, `invalid_state`, `unsupported`,
`timeout`, `cancelled`, `no_memory`, `im_failed`). No input or response is silently
truncated. Provider APIs can impose additional limits.

One synchronous outbound operation per channel is admitted; concurrent synchronous
callers or calls overtaking queued asynchronous sends receive `invalid_state`. There are no automatic retries. A receipt means
the backend accepted the request, not that the recipient read it. The Gateway
passes a cancellation callback and a deadline capped at 120 seconds or the parent
job's remaining time, whichever is shorter. Native providers must check them at
network boundaries. Native Telegram and QQ propagate them through JSON requests,
file upload chunks and inbound downloads. Telegram limits responses to 128 KiB,
media captions to 1,024 bytes and uploads to 16 MiB; text is split at UTF-8
boundaries and stops on the first failed chunk. A failed multi-chunk send may
already have delivered earlier chunks. QQ uses 1,500-byte text chunks, streams
Base64 uploads up to 16 MiB, and limits the final media caption (including the
filename label for files) to 1,500 bytes. Feishu and WeChat pass the same deadline and cancellation checks into their native clients;
an in-flight SDK socket wait can still delay cancellation until its bounded timeout. Cancellation cannot undo an already accepted message.

`im.session.get{channel?, chat_id?}` (or `get()`) returns
`{status="selected", session_id=..., channel=..., chat_id=...}`; an unbound chat
returns `nil, {code="not_found", ...}`. A session ID fits a Lua integer when
possible, otherwise it is a decimal string.

Trusted router/console/service jobs also have:

- `im.session.select{session_id, channel?, chat_id?}`: open/validate the session,
  update the persistent binding, clear the prior pending input, and return the
  selected receipt. An invalid ID leaves the old binding unchanged. IDs accept a
  positive integer or a decimal string in `1..4294967295`.
- `im.session.command{message, channel?, chat_id?}`: handle `/session new`, `list`,
  `switch <id>` or `delete <id>`, returning the complete human-readable response.
  Command input is at most 1024 bytes. Output is bounded at 8 KiB, sufficient for
  the full 512-session list. Output storage is allocated against the Lua job's
  budget before command execution. A command failure may be represented as a
  user-facing response, matching the IM command protocol.

Models and MCP jobs cannot change chat bindings or execute `/session` commands.
NVS failure retains dirty binding state and returns an error; subsequent calls
retry persistence. The caller must not blindly retry side effects after an error,
deadline or lost response.


The native Feishu backend also uses this module through the Gateway. It selects
cards or text before sending, stops at the first failed request, and never
retries a failed card as another message. Upload, media message and optional
caption can partially succeed remotely; an error must not trigger blind replay.
Feishu has no separate capability group or model tool.

Host validation: `python3 components/lua_modules/lua_module_im/test_host/run_tests.py`
uses real Lua, Gateway and IM-binding implementations with NVS/Agent/network
doubles. No device credentials or real messages are used.

The native Gateway also provides `claw_im_gateway_send_message_async`: it copies
text/options, queues the request and completes exactly once after the backend
returns. The bounded internal worker pool starts lazily; the Router needs no Lua job or
forwarding worker. A bounded Gateway worker pool (default four, capped by
platform capacity) skips occupied platforms while preserving platform FIFO
order. One slow backend does not occupy the other workers. The default quota is 16 outstanding sends / 256 KiB, shared
with synchronous text/media APIs. Queue and active SDK calls retain backend leases
and quota through completion. Rejection transfers no callback ownership. Stop
cancels queued work and waits for a real SDK return; timeout never frees its owner.
The synchronous Lua API remains synchronous and does not enter this queue.

Web IM Catalog submissions publish typed `message` events through the same
Router ingress as platform IM; there is no direct Agent submission fallback.
Rules, admission errors and interrupt/input-request semantics therefore apply
to both paths. Catalog input records describe submission attempts; HTTP
acceptance still means queued, not completed routing.

Native coordinators may use `claw_im_gateway_try_send_message_async`; a busy
platform returns `ESP_ERR_NOT_FINISHED` without accepting a request or callback.
This lets Router park unaccepted work and keep other targets progressing.
