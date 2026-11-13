# Native Agent service

`claw_agent_service` owns session ownership records, accepted-input reply routes,
output aggregation and event-stream consumption. It borrows the host-owned Rust
AgentSystem; it has no dependency on Lua, IM, the router or capability dispatch.

Create before registering the Lua module; session operations require the Rust
runtime to be started. The single 8 KiB worker polls streams without blocking,
draining at most eight events per stream in each pass. Every received FFI event
is freed. Its synchronous callback runs outside the service mutex and borrows
event data only until return; it must be bounded and must not stop/delete the
service. Session operations may reenter from callbacks. Permission responses are
rejected until publication finishes to avoid clearing IM state before it is set.

The application bridge updates pending IM state before queuing a permission
notification; it clears that state on response/end/close and clears bindings on
deletion. Publication errors are logged, not retried. The service itself retains
no Lua closures, router handles or IM references. Reply lookup requires an exact
active session and turn; it never guesses a target from another turn. Background
turns inherit the last started turn's route, never a later queued input's route.

Lifecycle calls must be serialized by the host. Quiesce ingress and Lua jobs,
stop this service while Rust is still running, then delete the Lua runtime and
service before deinitializing Rust. Stop closes only streams opened by this
service and drains their terminal events. A stop timeout retains the live handle;
retry stop after the stream/callback progresses. Delete refuses a running service.
External native stream consumers must keep their own ownership and lifecycle.

Defaults: 128 tracked sessions, 32 simultaneous streams, 32 queued inputs per
stream, 32 KiB output per stream. Limits are explicit in config; allocation/queue
failure precedes submission. Model/MCP ownership is scoped by source, principal
and parent session, and remains valid after VM exit but not after service deletion
or device reboot. Native `claw_agent.h` remains available for independent consumers;
do not use it to mutate sessions managed by this service.

`test_host/run_tests.py` runs production service, Lua runtime/bindings and application
bridge with a Rust ABI double and IM/router doubles under ASan/UBSan. It verifies
FIFO routing, rejected submissions, no stream takeover, aggregation, callback
reentry, pending-response races, scoped access, integer precision and shutdown.
