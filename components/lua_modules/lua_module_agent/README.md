# Agent sessions

`local agent = require("agent")` manages native Agent sessions through the host session service.

## API

| Function | Purpose |
| --- | --- |
| `agent.session.create(options)` | Create a session and return its ID. |
| `agent.session.open(id)` | Open a session stream. |
| `agent.session.list()` | List visible session IDs. |
| `agent.session.submit(id, text)` | Queue a new session input. |
| `agent.session.respond(id, request_id, text)` | Respond to an ordinary permission request. Models and router rules cannot approve critical operations, even in sessions they create. |
| `agent.session.input(options)` | Respond to a request or interrupt and submit new input. |
| `agent.session.interrupt(id)` | Request graceful interruption. |
| `agent.session.cancel(id)` | Cancel foreground and background work. |
| `agent.session.close(id)` | Request stream closure. |
| `agent.session.delete(id)` | Delete a session and request closure. |

## Behavior

Sessions and inference outlive the calling Lua VM. Calls accept work; they do not wait for inference or return an assistant response.

## Details

```lua
local session = require("agent").session
local created, err = session.create({persistence = "ephemeral"})
if not created then return nil, err end
local opened, open_err = session.open(created.session_id)
if not opened then return nil, open_err end
return session.submit(created.session_id, "Describe the device status")
```

| API | Result and behavior |
| --- | --- |
| `create({persistence="persistent" or "ephemeral"})` | `{session_id, status="created"}`; does not open the stream. |
| `open(id)` | `{session_id, status="opened"}`; idempotent for this service's open streams. Refuses to adopt another native consumer's stream. |
| `list()` | Array of visible IDs. No more than 512 IDs per call; exceeding that limit fails explicitly. |
| `submit(id, text)` | `{session_id, status="accepted"}`; appends a new input even while another turn is running. |
| `respond(id, request_id, text)` | Accepted receipt with both IDs; resumes the pending permission request. Stale or not-yet-published requests fail. |
| `input({session_id, request_id, text})` | If a request ID is present, responds; otherwise interrupts the existing turn before submitting a new input. Omitted IDs come from the host context. |
| `interrupt(id)` | Requests graceful interruption of the foreground turn. |
| `cancel(id)` | Requests cancellation of foreground and background work. Later queued inputs retain the Rust session's FIFO semantics. |
| `close(id)` | Requests stream closure; cancellation/draining completes asynchronously. Persistent session data remains. |
| `delete(id)` | Deletes the live session and requests cancellation/closure if open. |

Control operations return `{session_id, status="accepted"}`. IDs are positive
32-bit integers; IDs above the Lua integer range are decimal strings. Use the
returned value directly. Strings containing NUL, fractional IDs, unknown options,
and input text above 64 KiB are rejected. For `input`, integer `request_id=0`
explicitly selects a new turn; a missing request ID inherits the host context.
`respond` always requires a positive request ID.

Operational failures return `nil, {code, message}`. Codes include `forbidden`,
`invalid_state`, `not_found`, `too_large`, `no_memory`, and
`agent_failed`. Session operations raise the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) if the job is cancelled or its deadline passes before the operation is submitted. Invalid Lua argument types raise an argument error. A failed call
must not be retried automatically: an interrupt or accepted operation can precede
a later allocation, transport, or delivery failure.

The host supplies identity and reply targets. Passing a Lua table cannot change
them. Console, router and trusted service jobs can manage host sessions. Model
and MCP jobs can access only sessions they created under the same source,
principal and parent-session scope during this process. A model cannot control
its own executing session. Ownership grants are not recovered across reboot;
persisted sessions then require host-managed selection. A list does not grant
access. Reply routes are copied for each accepted input and applied in FIFO order.

The service owns one fair polling worker, up to 32 open streams and 128 tracked
session records by default. Each stream allows 32 queued reply routes and 32 KiB
of aggregated output. Limits are host-configurable. The event bridge publishes
whole output at `OUTPUT_END`; exceeding the native aggregation limit emits an
explicit error, not a partial success. Closing releases stream buffers; deleting
releases its ownership record. Lua VM exit does neither. Use explicit close/delete
when a workflow no longer needs its sessions. These resources are service-owned,
not allocated from a particular VM's memory budget.
