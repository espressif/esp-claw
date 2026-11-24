# router — event rules

## Delivering an App command

A native device event can match an action such as `{"type":"app_command","input":{"app_id":"player","command":"pause","payload":{},"reply":true}}`. The target manifest must authorize both the rule ID and the native ingress principal. The action completes on queue admission. `router.result(event_id)` includes the requested `command_ids` and the first `command_id`. Use `app.command_result(command_id)` with the originating authority to obtain a business reply. Rules can collect up to four such IDs per event. An offline App is never started by this action.

`require("router")` manages persistent event rules and queued events. The host
owns the router and its worker; Lua cannot stop or destroy the service.

```lua
local router = require("router")
return router.list()
```

- `list()` returns all rule definitions; `get(id)` returns one.
- `snapshot()` returns `{rules, revision}` from the same immutable version.
- `replace(rules, revision)` atomically replaces the document only if the revision
  is still current; success returns `{status="saved", revision=...}`. Revisions
  are instance-scoped decimal strings; reread after reconnect/reboot.
- `stats()` returns queued/active/admitted counts, admitted envelope bytes,
  retained snapshot counts/bytes and the current revision.
- `add(rule)` and `update(rule)` persist an entire definition; IDs are unique.
- `remove(id)` deletes a definition. `reload()` loads DATA rules and never repairs
  malformed/legacy rules from recovery defaults.
- `cancel(event_id)` requests cancellation of queued or active work.
- `purge(event_type?, source?)` cancels matching queued or parked events; returns
  `{status="cancel_requested", cancelled=N}`. It does not cancel accepted active work.
- `result(event_id)` returns the terminal receipt for that ID; `pending` means
  admitted but unfinished, `not_found` means unknown, foreign or evicted. The
  host retains 32 receipts by default (maximum 128), including `event_id`;
  receipts are in RAM and reset on reboot. Recent duplicate IDs are rejected.
- `last_result()` returns the latest processed event's route, counters, error,
  first rule ID, acknowledgement, executed `revision` and decimal `handled_at_ms`.

Mutations return `{status="saved"|"removed"|"cancel_requested"}`. Operational
errors return `nil, {code, message}`; argument type errors raise. Queued cancellation and expiry release their envelope independently of active
keys and slots; even a stuck same-key action cannot prevent queue cleanup. Cancellation is
cooperative and does not undo accepted external operations. Model/MCP jobs can
cancel only events with the same source, principal and parent-session context.
Rule editing is a device automation control-plane operation; it is not a sandbox
boundary against callers already authorized to change the device's configuration.

Rules are an ordered JSON array on disk. One definition:

```lua
return require("router").add {
  id = "sensor_log", enabled = true, consume_on_match = true,
  match = {event_type = "sample", source = "sensor"},
  actions = {{type = "run_script", input = {
    path = require("storage").join_path(require("storage").get_root_dir(), "scripts/sample.lua"),
    args = {payload = "{{event.payload}}"}, timeout_ms = 5000
  }}}
}
```

The host must create `sample.lua` before using this example. Optional rule fields
are `description`, `ack`, `vars`, `match`, `enabled` (true) and
`consume_on_match` (false). Matching fields are `event_type`, `event_key`, `source`,
`channel`, `chat_id`, `content_type`, `text`, `text_match_rule` (`exact` or `prefix`).
Missing/empty fields match anything; other fields match exactly. Prefix text
matching trims leading ASCII whitespace and requires a word boundary. `event_key`
is `text` for message events, otherwise `message_id` or `event_id`.

Actions execute in order: `run_script` accepts `{path,args?,timeout_ms?}`;
`emit_event` accepts the envelope documented by `event_publisher`; `drop` has no
input and ends processing. An action error stops the event unless `fail_open=true`.
Native `im_send` accepts `{message,channel?,chat_id?,message_id?,event_type?,link_url?,link_label?}`.
The application supplies its nonblocking adapter; omitted destinations use the
trusted host route, and restricted callers cannot override that route. Completion
means the platform backend returned, not remote delivery. The application also injects
`agent_input` with `{text,session_id?,request_id?}`; without that adapter the action
returns not-supported. Numeric IDs accept positive numbers or decimal strings.
These fixed native actions use the same ordered rule and failure semantics as
scripts. Existing Lua scripts remain supported.
If a native adapter returns `ESP_ERR_NOT_FINISHED` before accepting work, the
router retries that action every 10 ms within its original action/event deadline.
Earlier actions are not replayed; cancellation and other routing keys continue
to progress. Accepted actions retain exactly one completion callback.
`consume_on_match` ends processing after that rule. Defaults: 32 rules, eight
actions/rule, 128 KiB document, 16 queued events, 5 s/script and 10 s/event,
including queue time. Script timeout is positive and at most 30 s. Queue full and
Lua worker exhaustion return busy; there is no automatic replay.

`{{event.field}}`, `{{vars.field}}`, `{{rule.id}}` and `{{match.remainder}}` render
action inputs and acknowledgements. A whole-value placeholder preserves its JSON
type; embedded placeholders require scalar values. Missing references fail.
`match.text` and `match.rule` expose the text matcher. Event numeric IDs/timestamps
are decimal strings. Rendered inputs are limited to 64 KiB. There is no `last`
output or capability dispatch; put dependent operations in the same Lua script.
In-flight events retain their rule snapshot while CRUD/file I/O remains available.
One coordinator advances a resumable execution state machine. A separate result
worker invokes `on_result` with the original immutable host context; slow callback
I/O cannot block coordination. Callback envelopes remain charged to admission,
so result backlogs apply bounded backpressure and stop drains both workers. Lua completion
updates the execution's reserved result slot and wakes the coordinator; there is
no per-action waiting task or semaphore. Four slots advance distinct trusted keys
by default (maximum 16); `max_active_events=1` allows one active action; an unaccepted native retry may
yield the slot to another key. Keys
use host Session first, then host channel/chat, then an optional host-supplied principal/lane pair, then a common unkeyed fallback.
Event source/session/chat fields cannot change scheduling authority. Native actions also acquire FIFO leases for their actual target Session or
channel/chat; different host lanes cannot overlap on that resource. Leases last
through real completion. Same-key events, rules and actions remain ordered; callbacks may arrive before begin returns. Idle
coordination sleeps until publication, completion, cancellation or the next action/event
deadline. Cancellation retains an active job until its real completion.
Save failure retains the previous definition; interrupted FAT replacement recovers
its `.bak`. Corrupt or legacy rules fail explicitly and are never overwritten.

Event admission reserves count and bytes before copying. The default envelope
budget is 256 KiB (maximum 16 MiB), including copying, queued and active events.
Native actions inherit the smaller of the event deadline and the configured
`script_timeout_ms` cap, preserving the default forwarding-script deadline.
The cap is checked at actual native completion: late success is a timeout,
while timely completion stays successful if the coordinator resumes later.
An action timeout retains its slot until real completion; `fail_open` may then
continue if the event deadline still permits. Admission budgets are returned
only after the corresponding envelope/snapshot storage is freed.
Native templates for literal and string event fields are compiled on rule load;
whole fields borrow data until the service copies it, mixed strings allocate their
exact length. Arbitrary payload/vars/typed JSON uses the compatibility renderer,
constructed only when needed. Script args keep their existing JSON contract.

Current, retained and candidate snapshots share a default four-snapshot / 4 MiB
budget (maximum 32 / 32 MiB; at least two snapshots). Exhaustion fails before
persisting a candidate. Temporary parsing/serialization is additionally bounded
by the document limit and serialized by the edits lock. Rule writes run in the
calling management task, not the event worker. Stop also drains admitted file
transactions; timeout retains their owner until the real caller exits.

Fresh SYSTEM recovery rules submit ordinary input without a preceding working
notification. They use `im_send` and `agent_input`; existing DATA rules
and compatibility scripts are preserved. `tools/router_native_migration.py`
creates a separately validated candidate and original backup from exported rules
and the actual exported SYSTEM scripts. Explicit script timeouts and custom
forwarders are not converted. Review and apply using `snapshot()` / `replace()`;
restore the original through the same API if needed. No migration runs at boot.

Native emits and Lua relays share the eight-hop causal limit and original
deadline; Router-created jobs inherit the next hop as trusted host metadata.
Web IM and platform IM input both pass through these rules. Scheduler action
results are reported through the authenticated result bridge; input acceptance
does not imply Agent turn completion or remote message delivery.
The migration tool option `--remove-working-reply` disables only the unchanged
built-in pre-input working reply in a separately reviewed candidate.

A native action returning `ESP_ERR_NOT_FINISHED` retains its snapshot, target
FIFO ticket, host lane and original deadline in pre-reserved parked state, then
yields its execution slot. `stats().parked` counts these admitted executions
separately from queued and active slots; their state remains charged to the
envelope budget. Earlier actions are not replayed. Router IM actions use the
Gateway try-admission API so a busy platform does not fill Router active slots.
