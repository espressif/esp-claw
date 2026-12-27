# Lua Touch

This module reads capacitive touch channels and state-change events from Lua.

## API

| Function | Purpose |
| --- | --- |
| `touch.new(name?, opts?)` | Open touch channels (`opts = {device?, gpios?, threshold_milli?, thresholds?, debounce_active?, debounce_inactive?, sample_period_ms?, sample_cfg_num?}`). |
| `keys:read()` | Return `{ count, any_pressed, pressed_count, keys }` (`index`, `channel`, `gpio`, `pressed`, `raw`, `delta`, `threshold`). |
| `keys:is_pressed(index)` | Return debounced press state for 1-based channel `index`. |
| `keys:wait_event(timeout_ms?)` | Wait for touch event `{ index, channel, gpio, pressed }` or `nil, "timeout"`. Works with `wait.any()`. |
| `keys:name()` | Return the configured device name string. |
| `keys:info()` | Return `{ device, count, gpios, channels, thresholds, sample_period_ms, debounce_active, debounce_inactive }`. |
| `keys:close()` | Release the touch channels and controller (or use `<close>`). |

## Options table
- `device`: optional name returned by `keys:name()`
- `gpios`: array of touch GPIO numbers (optional when board declares `touch_keys`, required otherwise)
- `threshold_milli`: single permille threshold (`1..1000`, default firmware Kconfig value)
- `thresholds`: per-channel array of permille thresholds (`1..1000`, length must match `#gpios`; mutually exclusive with `threshold_milli`)
- `debounce_active` / `debounce_inactive`: consecutive active/inactive frames (`0..1000`, `0` uses FSM default)
- `sample_period_ms` / `sample_cfg_num`: sampling period (`0..1000`) and sample count (`0..16`); `0` uses low-level default

## Details
- Only one `touch` handle can be open at a time (hardware controller singleton). Keep pads untouched for ~1s after `touch.new()` while the startup baseline calibrates.

## Example
```lua
local touch = require("touch")
local keys <close> = touch.new({ gpios = { 4, 5 }, thresholds = { 20, 25 } })
local ev = keys:wait_event(2000)
if ev then print(ev.index, ev.gpio, ev.pressed) end
```
