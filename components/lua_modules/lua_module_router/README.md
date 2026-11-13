# router — event rules

`require("router")` manages persistent event rules and queued events. The host
owns the router and its worker; Lua cannot stop or destroy the service.

```lua
local router = require("router")
return router.list()
```

- `list()` returns all rule definitions; `get(id)` returns one.
- `add(rule)` and `update(rule)` persist an entire definition; IDs are unique.
- `remove(id)` deletes a definition. `reload()` loads DATA rules and never repairs
  malformed/legacy rules from recovery defaults.
- `cancel(event_id)` requests cancellation of queued or active work.
- `purge(event_type?, source?)` cancels matching queued events; returns
  `{status="cancel_requested", cancelled=N}`. It does not cancel active work.
- `last_result()` returns the latest processed event's route, counters, error,
  first rule ID, acknowledgement and decimal `handled_at_ms`.

Mutations return `{status="saved"|"removed"|"cancel_requested"}`. Operational
errors return `nil, {code, message}`; argument type errors raise. Queued cancellation releases its slot when the worker drains it. Cancellation is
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
Save failure retains the previous definition; interrupted FAT replacement recovers
its `.bak`. Corrupt or legacy rules fail explicitly and are never overwritten.
