# Lua LEDC

`ledc` provides hardware PWM output from Lua.

## API

| Function | Purpose |
| --- | --- |
| `ledc.new(config)` | Open PWM (`gpio`, `frequency_hz`, `duty_percent?`, `duty_resolution_bits?`, `output_invert?`, `hpoint?`). |
| `pwm:start()` | Start PWM output. |
| `pwm:stop(idle_level?)` | Stop PWM output (`idle_level` `0` or `1`, default `0`) while retaining resources. |
| `pwm:set_duty(percent)` | Update PWM duty cycle (`0..100`). |
| `pwm:set_frequency(hz)` | Update PWM frequency in Hz (fails if timer is shared). |
| `pwm:get_info()` / `pwm:info()` | Return `{ gpio, channel, timer, frequency, resolution, duty, hpoint, output_invert, timer_ref_count }`. |
| `pwm:close()` | Release GPIO, channel, and timer resources (or use `<close>`). |

## Config table
- `gpio`: required output GPIO
- `frequency_hz`: required positive PWM frequency in Hz
- `duty_percent`: optional, defaults to `50`
- `duty_resolution_bits`: optional (`1..SOC_LEDC_TIMER_BIT_WIDTH`); omitted auto-selects the highest suitable resolution for `frequency_hz`
- `output_invert`: optional boolean, defaults to `false`
- `hpoint`: optional phase point (`0 .. (1 << resolution) - 1`), defaults to `0`

## Details
- Compatible handles sharing the same mode, frequency, and resolution share one LEDC timer; `set_frequency()` rejects changes while `timer_ref_count > 1`.
- Duty changes while stopped take effect on the next `start()`. Use `pwm:close()` or `<close>` to release resources promptly.

## Example
```lua
local ledc = require("ledc")
local pwm <close> = ledc.new({ gpio = 4, frequency_hz = 5000, duty_percent = 25 })
pwm:start()
pwm:set_duty(75)
pwm:stop()
```
