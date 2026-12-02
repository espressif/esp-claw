---
{
  "name": "scheduler",
  "description": "Manage persistent timer rules and inspect accepted or missed scheduled events through the Lua scheduler module."
}
---

# Scheduler management

Use `require("scheduler")` inside a Lua tool. `list()` and `get(id)` return structured state. `add(table)` creates a definition and `update(table)` replaces it; use `remove(id)`, `enable(id, boolean)`, `pause(id)`, `resume(id)`, `trigger(id)`, or `reload()` to control schedules.

For field limits and errors, read the `scheduler` documentation as `builtin_lua_modules` shows. Use stable unique ids. Inspect the existing state before changing it. Absolute millisecond timestamps must be decimal strings on this device, for example `start_at_ms = "1893456000000"`. Returned millisecond fields are strings too. Relative `interval_ms = 60000` is safe as a Lua integer.

Supported kinds: `once` requires `start_at_ms`; `interval` requires positive `interval_ms`; `cron` requires five local-time fields. Cron follows standard crontab syntax: lists, ranges, steps, and month/weekday names such as `0,30`, `*/15`, `9-17/2`, `jan,jul`, so weekdays at 08:30 are `30 8 * * mon-fri`; `@hourly`, `@daily`, `@weekly`, `@monthly`, and `@yearly` also work, `@reboot` does not. Absolute and cron rules wait for a valid clock; relative intervals can run before synchronization.

```lua
local scheduler = require("scheduler")
local saved, err = scheduler.add({id = "daily_check", kind = "cron", cron_expr = "0 8 * * *",
    event_key = "daily_check", text = "Check today's tasks", payload_json = {purpose = "daily_check"}})
if not saved then return nil, err end
return scheduler.get("daily_check")
```

Schedules publish events; router rules and their Lua scripts define the follow-up work. Configure a matching router rule before relying on Agent wake-up or message delivery. `trigger(id)` acknowledges event acceptance, and does not prove that a script, message, or Agent turn completed.

Late ticks are skipped and counted. Past ticks are not replayed at restart. Failed publication becomes `error` without automatic retry. Do not retry an entire script after a result delivery failure: its schedule change may already have committed. An accepted event count is a best-effort checkpoint, not an exactly-once guarantee.
