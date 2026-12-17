# Lua GPIO

This module provides GPIO configuration, digital I/O, and edge-interrupt event waiting from Lua.

## API

| Function | Purpose |
| --- | --- |
| `gpio.new(pin, opts?)` | Open a managed GPIO handle (`opts = {mode?, pull?, level?, drive?, intr?, queue_size?}`). |
| `pin:set_level(level)` | Drive output level (`0` or `1`). |
| `pin:get_level()` | Read pin level (`0` or `1`). |
| `pin:toggle()` | Invert output level and return the new level (`0` or `1`). |
| `pin:wait_event(timeout_ms?)` | Wait for interrupt event `{ level, timestamp_us }`, or `nil, "timeout"`. Works with `wait.any()`. |
| `pin:info()` | Return `{ pin, mode, pull, intr, closed }`. |
| `pin:close()` | Disable interrupt, reset pin, and release ownership (or use `<close>`). |
| `gpio.set_direction(pin, mode)` | Legacy pin-level direction setup (`"input"`, `"output"`, `"input_output"`, `"output_od"`, `"input_output_od"`, `"disable"`). |
| `gpio.set_level(pin, level)` | Legacy set output level (`0` or `1`). |
| `gpio.get_level(pin)` | Legacy read pin level (`0` or `1`). |
| `gpio.close(pin)` | Legacy reset and release (idempotent). |

## Details
- Import with `local gpio = require("gpio")`.
- `opts.mode`: `"input"` (default), `"output"`, `"input_output"`, `"output_od"`, `"input_output_od"`, `"disable"`.
- `opts.pull`: `"none"` (default), `"up"`, `"down"`, `"updown"`.
- `opts.level`: optional `0` or `1` latched before enabling output direction to avoid startup glitches.
- `opts.drive`: optional `"5ma"`, `"10ma"`, `"20ma"`, `"40ma"`, or integer `0..3`.
- `opts.intr`: `"none"` (default), `"posedge"`, `"negedge"`, `"anyedge"`, `"low"`, `"high"`.
- `opts.queue_size`: interrupt queue depth (`1..128`, default `16`).
- Use `<close>` or `pin:close()` / `gpio.close(pin)` to release pins promptly; job exit cleans up remaining handles.

## Example
```lua
local gpio = require("gpio")
local btn <close> = gpio.new(0, { mode = "input", pull = "up", intr = "negedge" })
local ev = btn:wait_event(1000)
if ev then
    print(ev.level, ev.timestamp_us)
end
```
