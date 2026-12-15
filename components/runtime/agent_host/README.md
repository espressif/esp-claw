# Device Agent host

`agent_host` owns session ownership records, accepted-input reply routes,
output aggregation and event-stream consumption. It borrows the host-owned Rust
AgentSystem; it has no dependency on Lua, IM, the router or capability dispatch.

Create before registering the Lua module; session operations require the Rust
runtime to be started. The single 8 KiB worker polls streams without blocking,
draining at most eight events per stream in each pass. Every received FFI event
is freed. Its synchronous callback runs outside the service mutex and borrows
event data only until return; it must be bounded and must not stop/delete the
service. Session operations may reenter from callbacks. Permission responses are
rejected until publication finishes to avoid clearing IM state before it is set.

Events go first to up to `AGENT_HOST_MAX_OBSERVERS` notification observers in
registration order, then to the single accepting `on_event` sink. An observer
may claim an event (the CLI claims its own Sessions), hiding it from later
observers and the sink. Observers must stay bounded and must not call this
service; removal waits for an in-flight call. A pinned `OUTPUT_END` retry reaches
only the sink, so observers see each event once. The IM host observes Session
response/end/close/deletion and Web IM observes transient previews; the
application sink sends operation prompts directly through the IM gateway.
Web IM reads the live operation snapshot from session history.
Publication errors are logged, not retried. The service itself retains
no Lua closures, router handles or IM references. Reply lookup requires an exact
active session and turn; it never guesses a target from another turn. Background
turns inherit the last started turn's route, never a later queued input's route.

An operation snapshot is available only while the request is pending. The native
IM handler calls `agent_host_session_respond_im` to verify the session, channel,
chat, initiating sender, and request ID. Web IM uses a random per-tab sender key. Editable router rules cannot approve critical operations.
A response or withdrawal clears the snapshot and the pending IM request.

Lifecycle calls must be serialized by the host. Quiesce ingress and Lua jobs,
stop this service while Rust is still running, then delete the Lua runtime and
service before deinitializing Rust. Stop closes only streams opened by this
service and drains their terminal events. A stop timeout retains the live handle;
retry stop after the stream/callback progresses. Delete refuses a running service.
External native stream consumers must keep their own ownership and lifecycle.

`AGENT_HOST_DEFAULT_CONFIG()` recommends 128 tracked sessions, 32 simultaneous
streams, 32 queued inputs per stream and 32 KiB output per stream. Zero limits
are rejected rather than defaulted; allocation/queue
failure precedes submission. Model/MCP ownership is scoped by source, principal
and parent session, and remains valid after VM exit but not after service deletion
or device reboot. Native `claw_agent.h` remains available for independent consumers;
do not use it to mutate sessions managed by this service.

`agent_host_console` provides the `ask`, `ask_once`, `session`, `respond` and
`skill` console commands. Create it right after the service so its observer is
first and claims CLI-created Sessions through a private mailbox; register its
commands from the `claw_console` registration hook. Delete it after the console
engine and before this service.

Native asynchronous input uses `agent_host_session_input_async`. One acceptance
receipt per Session is polled by the existing stream worker. It reserves the
reply route before calling Rust, then waits for acceptance before reading that
Session's stream, so early TURN_STARTED events cannot outrun their route. Other
Sessions continue polling. This barrier is rechecked after every event callback,
including reentrant submission followed by session deletion. A terminal receive
error closes admission before notifying callers. Rejection rolls back the reserved route; accepted
inputs keep it until their turn starts. Synchronous input calls cannot overtake a
pending async acceptance. Rust combines interrupt + append in one actor command,
and `ESP_ERR_NOT_FINISHED` rejects temporary lock/receipt contention without
transferring ownership; the native Router adapter retries within its deadline.
For a nonzero request id, Rust validates and responds instead. Completion means actor acceptance,
not LLM completion; cancellation cannot retract an already accepted input.
Already requested cancellation rejects before Rust admission. Control and
completion callbacks run outside the service mutex and reject lifecycle
self-joins, just like stream callbacks; keep them bounded.

The C ABI begin/poll/cancel functions never wait for actor acknowledgements or a
busy runtime lock. At most 32 receipts / 256 KiB of submitted text are outstanding,
with 64 KiB per input. Synchronous and async Rust APIs share each live actor's 128-input /
4 MiB text budget; permits stay attached through its mailbox and inbox until
consumption. Control/close commands retain their independent reliable path.
These bounds cover queued input text, not all Agent memory or output events.
Stop retains callbacks until receipts terminate and streams drain; actor removal
closes and drains pending acknowledgements even if a cloned control still lives.

For `OUTPUT_END`, an event callback may return `ESP_ERR_NOT_FINISHED` only
before accepting the output. The host retains the existing bounded text and
route, pauses reads for that Session, and retries while other Sessions progress.
Accepted output and uncertain backend effects are never automatically replayed.
