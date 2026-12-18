---
{
  "name": "scheduled_task",
  "description": "Create, list, pause or remove scheduled reminders (once or recurring), including on-screen reminders, fixed IM messages, agent wake-ups and timed Lua scripts."
}
---

# Scheduled Task

## Create

Use `lua_exec` with `{CUR_SKILL_DIR}/scripts/add_scheduled_task.lua`. Explain the timing and target to the user, then use the requested settings. When the user requests direct setup, proceed once the required inputs are known.

### On-screen reminder every weekday

The bundled screen action uses LVGL and the system font. `display_ms` is 1–20000 (default 3000), and optional `sound` is a boolean (default `false` silent; `true` plays a short chime when audio output is available). Pass the JSON below as the top-level `lua_exec` arguments object (`path`, `args`, and `timeout_ms` are top-level siblings — do not nest `path` inside `args` and do not pass `code`):

```json
{"path":"{CUR_SKILL_DIR}/scripts/add_scheduled_task.lua","args":{"task_id":"weekday_water","kind":"cron","cron_expr":"30 8 * * mon-fri","mode":"run_script","script_path":"{CUR_SKILL_DIR}/scripts/screen_reminder.lua","script_args":{"text":"该喝水了","display_ms":3000},"script_timeout_ms":12000},"timeout_ms":60000}
```

### One-time IM reminder

Resolve the requested local date/time on the device. For example, to obtain tomorrow at 10:00, run this as `lua_exec.code` and use the returned decimal string for `args.start_at_ms`:

```lua
local clock = require("time").clock()
if not clock.valid then return nil, {code = "clock_unavailable", message = "Device wall clock is not set"} end
local at = os.date("*t")
at.day, at.hour, at.min, at.sec, at.isdst = at.day + 1, 10, 0, 0, nil
return tostring(assert(os.time(at))) .. "000"
```

Call `add_scheduled_task.lua` with `task_id`, `kind="once"`, the resolved `start_at_ms`, `mode="send_message"`, `text`, `chat_channel`, and `chat_id`. It fires once automatically. For relative reminders such as "in 10 minutes," pass `delay_s` instead (for example, `"delay_s": 600`).

### Schedule a custom Lua script

Build an absolute DATA path with `storage.join_path(storage.get_root_dir(), ...)`. Use `io.open(path, "wb")`, check `file:write(source)` and `file:close()`, check syntax with `return require("runtime").check({path=path})`, and test-run it with `lua_exec` (`path`, not `runtime.run`) to confirm `ok=true` before registering. To read or write files in the action, use standard Lua `io.open`. Return a single value (e.g. `true` or one table `{...}`) on success—never multiple values—and `nil, {code=..., message=...}` on operational failure. Pass the verified path to the creation script with `mode="run_script"`.

### Input and result

- `task_id`: stable new ID, 1–56 lowercase letters, digits, underscores, or hyphens.
- `kind`: `once` with exactly one of `start_at_ms` or `delay_s` (1–31622400 seconds), `cron` with a five-field local `cron_expr` such as `30 8 * * mon-fri`, or `interval` with positive `interval_ms`. Prefer decimal strings for large millisecond values.
- `wake_agent` and `send_message` require `text`, `chat_channel`, and `chat_id`. For the current chat, use the incoming message envelope or the host fields returned by `require("runtime").context()`. `wake_agent` uses the enabled `im_any_message_agent` rule.
- `run_script` requires `script_path` and accepts an object `script_args`. `script_timeout_ms` is 1–30000, or 0/omitted for the 5000 ms action default. Set it above the script's own run time, such as the screen reminder's `display_ms` plus 2000 ms; otherwise each run fails with a timeout. The action also shares the Router event deadline including queue time. `lua_exec.timeout_ms` applies only to registering the task.
- `enabled` defaults to true. For recurring tasks, `trigger_count=0` (default) means unlimited. A `once` schedule has one automatic run.

Report creation only when the script returns `status="saved"`. Use the returned `task_id`, timing, `trigger_count`, and `router_rule_id`. To verify the action when requested, trigger the saved task and wait for its runtime status and action result. If the result was not delivered, use `scheduler.get(task_id)` and `router.get(router_rule_id)` before retrying. Report other errors with the returned field and message.

## List or change

Use `require("scheduler")` in `lua_exec` for `list()`, `get(id)`, `pause(id)`, and `resume(id)`. When changing a reminder's schedule or mute/sound preference, update the scheduled task and its `script_args` / router rule in place rather than only updating memory notes. To remove a task, use `lua_exec` with `{CUR_SKILL_DIR}/scripts/remove_scheduled_task.lua` and `{"task_id": "..."}`. It removes the task's dedicated `<task_id>_notify` or `<task_id>_run` rule and keeps shared rules. Report success only when `status="removed"`; if an error has `schedule_removed=true`, report the `failed_rule_ids` that remain.
