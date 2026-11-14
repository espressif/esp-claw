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
and Agent interfaces. The old unused local ingress formatter and direct-send
wrappers are removed rather than retained as a second dispatch path.

`python3 components/lua_modules/lua_module_im/test_host/local/run_tests.py` exercises
real Gateway/local objects, concurrent callbacks, stop/retry, callback replacement,
and instance isolation under ASan/UBSan.
