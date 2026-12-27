# Lua MCPWM

`require("mcpwm")` provides 1- or 2-channel motor/servo PWM with optional center-aligned counting, complementary outputs, and dead time.

## API

| Call | Result / behavior |
| --- | --- |
| `mcpwm.new(config)` | Open MCPWM timer/operator/channels with output stopped and pins low. |
| `pwm:start()` / `pwm:stop()` / `pwm:set_enabled(bool)` | Start or stop PWM output cleanly. |
| `pwm:set_duty(percent)` / `pwm:set_duty(ch, percent)` | Set duty (`0..100`) for channel `1` or `2` (`ch 2` disallowed in complementary mode). |
| `pwm:set_frequency(hz)` | Update frequency (temporarily stops running output). |
| `pwm:get_channel_count()` | Return `1` or `2`. |
| `pwm:info()` | Return `{ group_id, resolution_hz, frequency_hz, period_ticks, count_mode, complementary, dead_time_ns, channel_count, running, gpio, gpio_b? }`. |
| `pwm:close()` | Stop output and release resources (supports `<close>`). |

## Configuration
- `gpio` / `gpio_a` (required), `gpio_b` (optional secondary GPIO)
- `group_id`: `0 .. SOC_MCPWM_GROUPS - 1` (omitted auto-selects first available group)
- `resolution_hz` (`1000000`), `frequency_hz` (`1000`), `duty_percent` (`50`), `duty_percent_b` (`50`), `invert` (`false`), `invert_b` (`false`)
- `count_mode`: `"up"` (default) or `"up_down"` (center-aligned symmetric PWM)
- `complementary`: boolean (`false` default; requires `gpio_b`, pairs `gpio_b` as inverted `gpio_a`)
- `dead_time_ns`: non-negative nanoseconds (`0` default; requires `complementary = true` when `> 0`)

## Example
```lua
local mcpwm = require("mcpwm")
local pwm <close> = mcpwm.new({
    gpio_a = 4, gpio_b = 5, frequency_hz = 20000,
    count_mode = "up_down", complementary = true, dead_time_ns = 500, duty_percent = 40,
})
pwm:start()
```
