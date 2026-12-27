# Lua PCNT

This module provides hardware pulse counting, quadrature decoding, and watchpoint events from Lua.

## API

| Function | Purpose |
| --- | --- |
| `pcnt.new(opts)` | Create a pulse counter unit handle. |
| `pcnt.quadrature(opts)` | Create a preconfigured `1x`/`2x`/`4x` quadrature encoder unit (`gpio_a`, `gpio_b`). |
| `unit:add_channel(opts)` | Add a channel while the unit is disabled. |
| `unit:add_watch_point(val)` / `unit:remove_watch_point(val)` | Register or remove a watchpoint within `[low_limit, high_limit]`. |
| `unit:wait_event(timeout_ms?)` | Wait for watchpoint event `{ value, zero_cross }`, or `nil, "timeout"`. Works with `wait.any()`. |
| `unit:enable()` / `unit:disable()` | Enable or disable the PCNT unit (allows reconfiguring channels/filter after `stop()`). |
| `unit:start()` / `unit:stop()` / `unit:clear()` | Enable & start, stop, or zero the hardware counter. |
| `unit:get_count()` | Return the current pulse count as an integer. |
| `unit:info()` | Return `{ low_limit, high_limit, accum_count, enabled, running, channel_count }`. |
| `unit:close()` | Release the unit, channels, and GPIOs (or use `<close>`). |

## Config tables
- `pcnt.new(opts)`: `low_limit` (`-32768`), `high_limit` (`32767`), `accum_count` (`false`), `glitch_ns`, plus optional first-channel fields: `edge_gpio`, `level_gpio`, `pos_edge` (`"hold"|"increase"|"decrease"`), `neg_edge`, `high_level` (`"keep"|"inverse"|"hold"`), `low_level`, `invert_edge`, `invert_level`.
- `pcnt.quadrature(opts)`: `gpio_a` (req), `gpio_b` (req), `mode` (`"1x"|"2x"|"4x"`, default `"4x"`), `low_limit` (`-32768`), `high_limit` (`32767`), `accum_count` (`true`), `glitch_ns` (`1000`).
- `unit:wait_event()` `zero_cross` values: `"none"`, `"pos_zero"`, `"neg_zero"`, `"neg_pos"`, `"pos_neg"`.

## Example
```lua
local pcnt = require("pcnt")
local enc <close> = pcnt.quadrature({ gpio_a = 4, gpio_b = 5, mode = "4x" })
enc:add_watch_point(100)
enc:start()
local ev = enc:wait_event(2000)
if ev then print("reached", ev.value, ev.zero_cross) end
```
