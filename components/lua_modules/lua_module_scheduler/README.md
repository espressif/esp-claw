# Scheduler

`local scheduler = require("scheduler")` accesses persistent schedules through the host service.

## API

| Function | Purpose |
| --- | --- |
| `scheduler.list()` | Return schedules and runtime state. |
| `scheduler.get(id)` | Return one schedule entry. |
| `scheduler.add(item)` | Save a new complete schedule definition. |
| `scheduler.update(item)` | Replace an existing schedule definition. |
| `scheduler.remove(id)` | Remove a schedule. |
| `scheduler.enable(id, enabled)` | Enable or disable a schedule. |
| `scheduler.pause(id)` | Pause a schedule. |
| `scheduler.resume(id)` | Resume a schedule. |
| `scheduler.reload()` | Reload stored definitions. |
| `scheduler.trigger(id)` | Publish a schedule event and return an accepted receipt. |

## Schedule operations

Schedules survive Lua jobs. The host enables the service separately from module visibility.

## Details

- `list()` returns an array of entries and runtime state; `get(id)` returns one entry.
- `add(item)` / `update(item)` accept a complete table, with required `id` and `kind` (`once`, `interval`, or `cron`). Updates replace the definition. `enabled` defaults to true.
- Use the `scheduled_task` skill to create a reminder, wake the agent, or run a script on a schedule. This module saves schedule definitions and publishes their events. The Router must have a matching action for a schedule to do useful work.
- `remove(id)`, `enable(id, boolean)`, `pause(id)`, `resume(id)`, and `reload()` persist changes. They return `{id?, status = "saved" | "removed"}`.
- `trigger(id)` returns `{id, status = "accepted"}` when the event publisher accepts the event. It does not wait for a routed script or Agent response. In the firmware, state remains `running` until Router actions finish; inspect
  `get(id)` for their result. A manually triggered paused schedule stays paused.

All methods return `nil, {code, message}` on service, validation, capacity, or storage errors. Invalid Lua argument types raise an error. An entry being published or awaiting a completion receipt cannot be changed; reload also returns `busy` while either is in progress. Never retry a whole script automatically after a result delivery error.

Schedule fields:

| Field | Contract |
| --- | --- |
| `id` | 1–63 UTF-8 bytes, no NUL |
| `start_at_ms`, `end_at_ms` | Unix epoch milliseconds; nonnegative integer or decimal string, maximum 253402300799999; zero means unspecified. A `once` schedule requires a positive `start_at_ms` and fires automatically once at that time. |
| `interval_ms` | Positive interval for `interval` |
| `cron_expr` | Vixie/cronie syntax in local time: five fields (minute hour day-of-month month day-of-week), each a comma list of `*`, a value, or `A-B`, optionally with `/STEP`; month and weekday accept case-insensitive three-letter names, day-of-week 0 and 7 are Sunday, and when both day fields are restricted either may match. `@yearly`, `@annually`, `@monthly`, `@weekly`, `@daily`, `@midnight`, and `@hourly` are accepted; `@reboot` is not. `add`/`update` reject expressions that can never fire, such as `0 0 30 2 *`. At most 63 bytes |
| `max_runs` | Nonnegative integer; zero means no configured run limit |
| `event_type`, `event_key` | Defaults `schedule` and the schedule id; at most 31 and 95 bytes |
| `source_channel`, `chat_id` | Defaults `time` and empty; at most 15 and 95 bytes |
| `content_type`, `session_policy` | Defaults `trigger`; policy supports `trigger/chat/global/ephemeral/nosave`; at most 23 bytes |
| `text` | At most 255 bytes |
| `payload_json` | JSON value or JSON text, normalized to at most 511 bytes; embedded NUL is rejected |

Millisecond fields in returned state and events are **decimal strings** to preserve exact values on 32-bit Lua. Lists and payloads are never silently truncated. The service supports up to 128 entries (host default: 32), and bounded 256 KiB persistence documents. It does not use Lua's log buffer as a data channel.

Missed ticks are counted and skipped; restart does not replay past ticks. `run_count` and `last_success_ms` track completed routing actions in the firmware (`await_completion=true`). An `agent_input` action completes at actor acceptance, not when its turn finishes; an `im_send` action completes when its backend returns, not at remote delivery. A failed or uncertain publication becomes `error` and is not automatically retried. `resume`, an update, or a manual trigger is an explicit new attempt.

At startup, an unusable definition file is moved to `schedules.json.corrupt` and the service starts empty, and an unreadable checkpoint is discarded; `reload()` rejects invalid definitions and keeps the current schedules. Definition success remains success if the subsequent runtime checkpoint fails; the failure is logged. The firmware checkpoints `running` before publishing; an uncertain in-flight operation becomes `error` after restart and is not replayed. Power loss can still lose the latest completion count: this API does not promise exactly-once delivery. Initial absolute schedules wait for the native time service to report a valid clock.

```lua
local scheduler = require("scheduler")
local result, err = scheduler.add({id = "heartbeat", kind = "interval", interval_ms = 60000,
    event_type = "schedule", text = "Check sensors", max_runs = 10})
if not result then return nil, err end
return scheduler.get("heartbeat")
```

The host can disable or enable the native service without rebuilding Lua VMs. Bindings borrow a stable service reference; disabling drains borrowers before deleting the native service and retains stored schedules/checkpoints. Calls while disabled return `unavailable`.
