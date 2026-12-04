# Local/Web IM backend

`claw_im_local_create` owns the `web` and `local` registrations in a borrowed IM
Gateway. The host owns this object and serializes create/start/stop/delete. Use
`claw_im_local_register_cb` to attach a synchronous outbound callback, then start.
Availability requires both a started backend and a callback. Images/files are
unsupported; complete text and link metadata pass through without extra copies
or truncation. Cancellation is checked before callback dispatch; a callback doing
blocking work must also honor the request's borrowed control context.

All sends use the Gateway so lifecycle leases cannot be bypassed. Callbacks run
without native object locks; `web` and `local` may call concurrently. The callback
borrows the request and returns its exact result. Changing or detaching a callback
while it is executing returns `ESP_ERR_INVALID_STATE`. Re-registering the same
callback/context is idempotent even during execution.

Stop disables both channels and drains their leases within one timeout budget.
A failed stop preserves the object and requires a successful retry before restart
or deletion. Self-stop from a callback fails without disabling the backend.
Delete unregisters both channels; the Gateway must remain alive until then.
Quiesce public API callers before deletion. Detach a callback successfully before
freeing its user context.

The application Web UI callback only queues a catalog notification; its context
is owned by the HTTP service. Web session input uses the existing native catalog
and Agent interfaces.

Web IM Catalog submissions publish typed `message` events through the same
Router ingress as platform IM; there is no direct Agent submission fallback.
Rules, admission errors and interrupt/input-request semantics therefore apply
to both paths. Catalog input records describe submission attempts; HTTP
acceptance still means queued, not completed routing.
