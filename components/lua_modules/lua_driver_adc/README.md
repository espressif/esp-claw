# Lua ADC (one-shot)

This module reads one-shot raw samples and calibrated millivolts from an ADC-capable GPIO.

## API

| Function | Purpose |
| --- | --- |
| `adc.new(gpio, config?)` | Open an ADC channel handle (`config = {atten?, bitwidth?}`). |
| `ch:read_raw()` | Return current raw ADC sample as an integer. |
| `ch:read_mv()` | Return calibrated voltage in millivolts (raises if calibration unavailable). |
| `ch:raw_to_mv(raw)` | Convert a non-negative raw reading to millivolts using channel calibration. |
| `ch:is_calibrated()` | Return whether calibration is available on this channel. |
| `ch:get_config()` / `ch:info()` | Return `{ gpio, unit, channel, atten, bitwidth }`. |
| `ch:close()` | Release the channel handle (or use `<close>`). |

## Details
- `config.atten`: optional attenuation constant (`adc.ATTEN_DB_0` default, `ATTEN_DB_2_5`, `ATTEN_DB_6`, `ATTEN_DB_12`).
- `config.bitwidth`: optional bit-width constant (`adc.BITWIDTH_DEFAULT` default, supported `BITWIDTH_9`..`BITWIDTH_13`).
- `unit` in `get_config()` / `info()` is 1-based (`1` = ADC1, `2` = ADC2); `channel` is 0-based.
- Calibration probes `adc_cali_check_scheme()` and selects curve-fitting with line-fitting fallback when supported.
- Opening the same GPIO twice raises an error; multiple distinct channels on the same ADC unit share the unit safely via reference counting.

## Example
```lua
local adc = require("adc")
local ch <close> = adc.new(4, { atten = adc.ATTEN_DB_12 })
local raw = ch:read_raw()
if ch:is_calibrated() then
    print(string.format("raw=%d mv=%d", raw, ch:raw_to_mv(raw)))
end
```
