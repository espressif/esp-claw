# Lua System

This module describes how to correctly use system when writing Lua scripts.

## How to call
- Import it with `local system = require("system")`
- This module does not require manual initialization after `require`

## API

### `system.time()`
- Inputs: none
- Output: `integer | string`
- Returns the current Unix timestamp in seconds
- Integers outside the firmware's Lua integer range are returned as decimal strings, without floating-point rounding
- Raises an error only if the platform time call fails

### `system.date(format)`
- Inputs:
  - `format`: optional `string`, defaults to `"%Y-%m-%d %H:%M:%S"`
- Output: `string`
- Returns the formatted local time string using `strftime`-style placeholders
- Raises an error if the format is too long or produces an empty string

### `system.millis()`
- Inputs: none
- Output: `integer | string`
- Returns the device uptime in milliseconds
- On 32-bit Lua, returns a decimal string after the integer range is exceeded

### `system.uptime()`
- Inputs: none
- Output: `integer | string`
- Returns the device uptime in seconds

### `system.ip()`
- Inputs: none
- Output: `string | nil`
- Returns the current Wi-Fi STA IPv4 address
- Returns `nil` when the device is not connected or no IP address is assigned

### `system.info(options?)`
- Inputs: optional `{sections = {"chip", "version", "memory", "wifi", "ip", "cpu", "uptime"}}`
- Output: `table`
- Without options, includes all sections and the compatibility fields below. With `sections`, returns only the selected sections and `time_valid`.
- Sections `chip`, `version`, `memory`, `wifi`, `ip`, and `cpu` contain structured tables; `uptime` produces `uptime_ms`. CPU statistics report `supported = false` when FreeRTOS statistics are disabled. Unassigned IP fields are `json.null`.
- All unsigned counters and timestamps use integers, or decimal strings when outside the Lua integer range.
- Returns a table with these possible fields:
  - `uptime_s`: `integer`, uptime in seconds
  - `time`: `integer | string`, current Unix timestamp in seconds
  - `date`: `string`, formatted local time as `%Y-%m-%d %H:%M:%S`
  - `sram_free`: `integer`, free internal SRAM bytes
  - `sram_total`: `integer`, total internal SRAM bytes
  - `sram_largest`: `integer`, largest free internal SRAM block in bytes
  - `psram_free`: `integer`, free PSRAM bytes, present only when PSRAM exists
  - `psram_total`: `integer`, total PSRAM bytes, present only when PSRAM exists
  - `wifi_rssi`: `integer`, connected AP RSSI, present only when Wi-Fi STA is connected
  - `wifi_ssid`: `string`, connected AP SSID, present only when available

### `system.restart(delay_ms?)`
- Requests a device restart after 100–60000 ms; defaults to 500 ms
- Returns `{status = "accepted", delay_ms = ...}`, or `nil, {code, message}`; a pending restart returns `busy`
- The native timer belongs to the module instance and survives the calling job. Destroying the runtime cancels a pending restart. Acceptance does not mean the device has already restarted.

### `system.format_storage()`
- **Formats only DATA storage; settings in NVS (Wi-Fi, LLM, IM credentials) are kept.**
- Erases every DATA file; get explicit user confirmation first.
- Records a one-shot format request, then restarts after 500 ms through the same timer as `system.restart()`
- On the next boot, the active DATA storage (SD card or flash `storage` partition) is formatted before any service opens it, then the defaults in `/system/.recovery` are restored.
- Returns `{status = "accepted", delay_ms = 500}`, or `nil, {code, message}`: `unavailable` when the application did not wire formatting, `busy` while a restart is pending (no request is recorded), `format_failed` when the request could not be stored

### `system.sync_time()`
- Returns `{status = "accepted"}`, or `nil, {code, message}` if the native time service is unavailable
- Requests asynchronous SNTP synchronization. Requests coalesce; network readiness, retries, and shutdown are managed by the native service, independently of the Lua job or module enablement.
- `system.info().time_valid` reports clock validity; acceptance does not promise synchronization has completed

### `system.heap`
- Type: `table`
- Provides heap and task stack introspection helpers
- `system.heap.caps`: heap capability flags such as `DEFAULT`, `INTERNAL`, `SPIRAM`, `DMA`, `BIT8`, `BIT32`, `EXEC`, `IRAM_8BIT`, `RTCRAM`, and `RETENTION` when available
- `system.heap.get_info(caps)`: returns heap statistics for the selected capability flags
- `system.heap.get_task_watermarks()`: returns stack high-water marks for tasks
- `system.heap.get_current_task()`: returns stack high-water mark information for the current task

`system.heap.get_info(caps)` returns a table with these fields:
- `caps`: `integer`, capability flags used for the query
- `total_size`: `integer`, total heap size for the capability flags
- `free_size`: `integer`, free bytes
- `allocated_size`: `integer`, allocated bytes
- `minimum_free_size`: `integer`, minimum free bytes observed
- `largest_free_block`: `integer`, largest free block in bytes
- `allocated_blocks`: `integer`, allocated block count
- `free_blocks`: `integer`, free block count
- `total_blocks`: `integer`, total block count

`system.heap.get_task_watermarks()` returns an array of task tables with `name`, `task_number`, `state`, `current_priority`, `base_priority`, `stack_high_water_mark_words`, and `stack_high_water_mark_bytes`.

`system.heap.get_current_task()` returns `name`, `stack_high_water_mark_words`, and `stack_high_water_mark_bytes` for the current task.

## Example
```lua
local system = require("system")

print(system.time())
print(system.date("%Y-%m-%d %H:%M:%S"))
print(system.millis())
print(system.uptime())
print(system.ip())

local info = system.info()
print(info.sram_free)

local heap_info = system.heap.get_info(system.heap.caps.DEFAULT)
print(heap_info.free_size, heap_info.largest_free_block)

local task = system.heap.get_current_task()
print(task.name, task.stack_high_water_mark_bytes)
```

The host time-sync switch can change at runtime. A stable service reference prevents requests from borrowing a deleted instance; `sync_time` returns `unavailable` while disabled. Host timezone updates also refresh scheduler calculations.
