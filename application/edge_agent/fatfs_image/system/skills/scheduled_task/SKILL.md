---
{
  "name": "scheduled_task",
  "description": "Add, list, pause or remove timer-based scheduled tasks: periodic reminders, scheduled agent wake-ups, fixed IM messages, or scheduled Lua script runs. Prefer to use this skill rather than calling scheduler.add and router.add directly."
}
---

# Scheduled Task

## Add

Before changing anything, tell the user in plain words the timing, what will happen (for example "the agent will be woken up to check the weather"), the target chat or script with its `script_timeout_ms`, and the trigger count. Then run once with `lua_exec`; report an error directly and do not retry with changed arguments unless the user asks.

```json
{"path":"{CUR_SKILL_DIR}/scripts/add_scheduled_task.lua","args":{"task_id":"drink_water_reminder","kind":"cron","cron_expr":"6 17 * * *","mode":"send_message","text":"该喝水了","chat_channel":"feishu","chat_id":"ou_xxx"},"timeout_ms":60000}
```

Args:

- `task_id` (required): new stable id, at most 56 of `a-z 0-9 _ -`. An existing id is an error; nothing is updated.
- `kind` (required): `cron` with `cron_expr` (five local-time fields such as `30 8 * * mon-fri`, or `@hourly`/`@daily`/`@weekly`/`@monthly`/`@yearly`), or `interval` with `interval_ms` > 0.
- `mode` (required):
  - `wake_agent`: at each tick `text` arrives as a user message in the chat, handled by the existing `im_any_message_agent` rule. Needs `text`, `chat_channel`, `chat_id`.
  - `send_message`: sends the fixed `text` to the chat. Needs `text`, `chat_channel`, `chat_id`; adds router rule `<task_id>_notify`.
  - `run_script`: runs the absolute `.lua` `script_path` with object `script_args`. Adds router rule `<task_id>_run`. Each run must finish within `script_timeout_ms` (1–30000, default 0 keeps the 5000 ms router limit) or the schedule enters the error state; set it above the script's own run time, such as an on-screen reminder's display time plus 2000 ms.
- `trigger_count`: maximum runs, 0 (default) for unlimited. `enabled`: default true.

For the current chat, copy `channel` and `chat_id` from the user message envelope `<message channel="qq" chat_id="c2c:123456">`; use another target only when the user gives one.

After success, report `task_id`, mode, timing, trigger count, and the router rule id from the result.

## List Or Change

Use `require("scheduler")` in `lua_exec`: `list()`, `get(id)`, `pause(id)`, `resume(id)`, `remove(id)`. When removing a `send_message` or `run_script` task, also call `require("router").remove(rule_id)` for its `<task_id>_notify` or `<task_id>_run` rule. For other fields, read the `scheduler` documentation as `builtin_lua_modules` shows.
