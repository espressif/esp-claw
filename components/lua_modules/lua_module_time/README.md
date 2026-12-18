# Lua Time

Monotonic time, sleeps, periodic timers and wall-clock state through `local time = require("time")`. Read and format the wall clock with standard `os.time()` and `os.date()`.

## API

| Function | Purpose |
| --- | --- |
| `time.millis()` | Return monotonic uptime in milliseconds. |
| `time.elapsed_ms(start)` | Return elapsed milliseconds since a monotonic reading, including wraparound. |
| `time.sleep_ms(ms)` | Sleep the current job for milliseconds. |
| `time.sleep_us(us)` | Busy-wait for a short interval in microseconds. |
| `time.periodic(period_ms)` | Create a fixed-interval waiter. |
| `periodic:wait()` | Wait for the next interval; return whether it waited. |
| `periodic:reset()` | Restart the interval schedule from now. |
| `time.timer(delay_ms)` | Create a one-shot timer. |
| `timer:wait()` | Wait until the deadline; return whether it waited. |
| `timer:reset(delay_ms?)` | Reschedule from now, optionally changing the delay. |
| `time.clock()` | Return wall-clock validity, timezone and optional sync state. |
| `time.sync(options?)` | Request time synchronization, optionally waiting for an attempt; may be absent. |

## Conventions

- Arguments in milliseconds or microseconds must be integers; invalid arguments raise Lua errors.
- Sleeps, periodic waits and time synchronization waits raise the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) when the job is cancelled or its deadline passes.
- `time.sync` is present only when the firmware wires the native time synchronization service; its failures return `nil, {code, message}`.

## Monotonic Time

### `time.millis()`
- Returns the monotonic uptime in milliseconds as an integer.
- With 32-bit Lua integers the value wraps every 49.7 days and turns negative after 24.8 days. Measure intervals with `time.elapsed_ms(start)` or `time.millis() - start`; never compare two readings with `<`.

### `time.elapsed_ms(start)`
- Returns the milliseconds elapsed since the `time.millis()` reading `start`, correct across wrap-around for intervals shorter than 24.8 days.

## Sleeps

### `time.sleep_ms(ms)`
- Yields the job's task for `ms` milliseconds; negative values are clamped to `0`.

### `time.sleep_us(us)`
- Busy-waits `us` microseconds (at most 1000000) for short hardware timing; negative values are clamped to `0`. Use `time.sleep_ms()` for longer waits.

### `time.periodic(period_ms)`
- Returns a waiter that follows a fixed interval; `period_ms` must be a positive integer.
- `periodic:wait()` returns `true` when the call waited, or `false` when the deadline was already missed.
- `periodic:reset()` starts the schedule again from the current time.
- Usable as a wait source in `require("wait").any(...)`.

### `time.timer(delay_ms)`
- Returns a one-shot timer scheduled `delay_ms` milliseconds from creation (`delay_ms >= 0`).
- `timer:wait()` waits until the deadline and returns `true` if it waited or `false` if already expired.
- `timer:reset([delay_ms])` reschedules the timer from now, optionally updating its duration.
- Usable as a wait source in `require("wait").any(...)`.

## Wall Clock

### `time.clock()`
- Returns `{valid, timezone?, sync?}`:
  - `valid`: `true` once the wall clock is past 2024-01-01 UTC
  - `timezone`: the POSIX TZ string applied to `os.date()`
  - `sync`: present together with `time.sync`; `{state, attempts?, last_sync?, last_error?}` where `state` is `"disabled"`, `"idle"`, `"waiting_network"`, `"syncing"` or `"retry_wait"` (the last attempt failed and will be retried), `attempts` counts completed SNTP attempts, `last_sync` is the Unix time of the last success and `last_error` names the last failure

### `time.sync(options?)`
- Requests SNTP synchronization. Requests coalesce; network readiness, retries and periodic resynchronization are handled by the native service, independently of the Lua job.
- Without `wait_ms` returns `true` once the request is queued.
- With `{wait_ms = n}` (0..600000) waits, cancellably and within the job deadline, for the first attempt started after the request to finish and returns `true` on success.
- Errors: `disabled` (switched off in settings), `unavailable`, `sync_failed`, `timeout` (the per-call wait expired).

## Example

```lua
local time = require("time")

local start = time.millis()
local ticker = time.periodic(30)
for _ = 1, 10 do
    -- periodic work
    ticker:wait()
end
print("elapsed", time.elapsed_ms(start))

if not time.clock().valid and time.sync then
    assert(time.sync({ wait_ms = 10000 }))
end
print(os.date("%Y-%m-%d %H:%M:%S"))
```
