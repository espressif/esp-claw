# Lua System

Device identity, memory, task and restart information through `local system = require("system")`. Time and network information live in their respective modules.

## API

| Function | Purpose |
| --- | --- |
| `system.info()` | Return chip, firmware, reset reason and uptime. |
| `system.memory()` | Return available memory pool statistics. |
| `system.tasks()` | Return task statistics when available. |
| `system.cpu(options?)` | Sample CPU usage over a time window when available. |
| `system.restart(options?)` | Schedule a restart; Agent calls require `"approve":["system.restart"]`. |
| `system.cancel_restart()` | Cancel a pending restart. |

## Conventions

Time, sleeps and the wall clock live in the `time` module; network interfaces and Wi-Fi state live in the `net` module.

- Counters and sizes are integers; a value beyond the Lua integer range is returned as a float instead of wrapping.
- A function the firmware cannot support is absent rather than failing; check `if system.cpu then` before calling optional functions.
- Operational failures return `nil, {code, message}`. Invalid arguments raise Lua errors.
- Optional fields are omitted when the value is unavailable.

## Device

### `system.info()`
- Returns `{chip, firmware, reset_reason, uptime_s}`:
  - `chip`: `{model, revision, cores, features, mac?, flash_size?}`; `features` lists `"wifi"`, `"bt"`, `"ble"`, `"ieee802154"`, `"embedded_flash"` and `"embedded_psram"` when present, `mac` is the base MAC address and `flash_size` is in bytes
  - `firmware`: `{version, idf, app_name}`; `version` is the image version derived from the nearest `vX.Y.Z` Git tag, such as `0.2.0` or `0.2.0-3-g1a2b3c4d-dirty`
  - `reset_reason`: why the chip last reset: `"power_on"`, `"external"`, `"software"`, `"panic"`, `"interrupt_watchdog"`, `"task_watchdog"`, `"watchdog"`, `"deep_sleep"`, `"brownout"`, `"sdio"`, `"usb"`, `"jtag"`, `"efuse"`, `"power_glitch"`, `"cpu_lockup"` or `"unknown"`
  - `uptime_s`: seconds since boot

## Memory and Tasks

### `system.memory()`
- Returns a table keyed by pool name: `internal`, `psram` and `dma`, each `{total, free, min_free, largest_block}` in bytes; `min_free` is the lowest free size since boot. Pools that are not present, such as PSRAM on boards without it, are omitted.

### `system.tasks()`
- Returns an array of `{name, state, priority, base_priority, stack_free_bytes, core?}`. `stack_free_bytes` is the stack high-water mark; `core` is present for pinned tasks.
- Present only when the FreeRTOS trace facility is enabled.

### `system.cpu(options?)`
- Samples CPU load over `{window_ms = n}` (1..60000, default 500) and returns `{window_ms, usage_percent, cores, tasks}`. `cores` holds the busy percentage of each core; `tasks` is the `system.tasks()` array where each entry also has `cpu_percent`, its share of one core during the window. The call blocks for the window; it raises the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) when the job is cancelled or its deadline passes.
- Present only when FreeRTOS run time statistics are enabled.

## Restart

### `system.restart(options?)`
- Present only when the application provides restart support.
- `{delay_ms = n, reason = "..."}`: `delay_ms` 0..86400000 (default 500), `reason` 1..31 bytes (default `"lua"`) recorded in the device log.
- Returns `true` once scheduled. The pending restart belongs to the application and survives the calling job. Before restarting, the application stops its services in order.
- Errors: `busy` while another restart is pending or running, `restart_failed`. Raises the job termination error if the job is cancelled or its deadline passes before the restart is scheduled.
- Agent calls need the user's approval: unless the `lua_exec` or `lua_run` call lists `"approve":["system.restart"]`, it returns `nil, {code = "approval_required"}` without scheduling. The user confirms such a call before the script runs.

### `system.cancel_restart()`
- Cancels the pending restart and returns `true`. Errors: `not_pending`, `busy` once shutdown has started or when the pending restart applies `storage.format_data()`, `cancel_failed`.

## Example

```lua
local system = require("system")

local info = system.info()
print(info.chip.model, info.firmware.version, info.uptime_s)
print("internal free", system.memory().internal.free)

if system.cpu then
    local cpu = assert(system.cpu({ window_ms = 200 }))
    print("cpu", cpu.usage_percent)
end
```
