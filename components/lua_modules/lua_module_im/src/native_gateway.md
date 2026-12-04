# Native IM Gateway

`claw_im_gateway_create` owns channel metadata, copied backend operations, admission state and synchronization. Backend objects and the ingress callback context are borrowed until they are unregistered and the gateway is deleted. The gateway has no dependency on the capability registry, Lua, JSON or Agent sessions.

The host serializes backend registration, start, drain, stop and unregister. New registrations are disabled. Start enables ingress before the provider begins receiving; `is_ready` separately controls outbound availability. Registration is idempotent only for an identical backend. Channel names are copied (15 bytes maximum); capacity defaults to 8 and is limited to 32.

The optional `network_ready` callback gates platform connection workers: `wait_network` blocks a worker, polling every 200 ms, until the callback reports ready or the worker's stop flag is set. NULL means always ready. Outbound sends are not gated, so offline-capable channels such as Local stay available.

Concurrent callers may send and publish ingress. One outbound send per channel is admitted; another returns `ESP_ERR_INVALID_STATE` without retry. Different channels can send concurrently, so a provider registered for multiple channels must synchronize its own mutable state. Callbacks run outside gateway locks. Readiness checks and ingress callbacks also hold leases on the backend. No callback may escape asynchronously with borrowed message pointers.

To stop a backend, call `drain_platform`: it disables new calls and waits for existing leases, then stop the provider's own tasks and unregister. A timeout retains the live backend and can be retried. Terminal gateway `stop` disables all admission and drains all channels. Delete requires a stopped gateway, all backends unregistered, and host callers quiesced. Self-draining from a callback is rejected, including through nested calls to another gateway.

Text/caption/payload limits are 64 KiB; chat/message/sender IDs 95 bytes; paths 255 bytes. Limits reject the whole input, never truncate it. Unsupported image/file operations return `ESP_ERR_NOT_SUPPORTED`; backend failures are preserved. A successful send means the backend accepted the operation, not that a remote user read it. Each synchronous request may borrow a control context. Admission checks cancellation/deadline before invoking the provider; providers use `check_control` and `remaining_ms` at transport boundaries. The deadline uses monotonic microseconds, and controls must not escape into background tasks. Transport limits and in-flight cancellation support are additional constraints documented by each provider.

## Asynchronous sends

The Gateway also provides `claw_im_gateway_send_message_async`: it copies
text/options, queues the request and completes exactly once after the backend
returns. The worker pool (default four, capped by platform capacity) starts lazily
and skips occupied platforms while preserving platform FIFO order, so one slow
backend does not occupy the other workers and the Router needs no Lua job or
forwarding worker. The default quota is 16 outstanding sends / 256 KiB, shared
with synchronous text/media APIs. Queue and active SDK calls retain backend leases
and quota through completion. Rejection transfers no callback ownership. Stop
cancels queued work and waits for a real SDK return; timeout never frees its owner.
The synchronous Lua API remains synchronous and does not enter this queue.

Native coordinators may use `claw_im_gateway_try_send_message_async`; a busy
platform returns `ESP_ERR_NOT_FINISHED` without accepting a request or callback.
This lets Router park unaccepted work and keep other targets progressing.
