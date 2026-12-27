# Lua Fuel Gauge

`local fuel_gauge = require("lib_fuel_gauge")` reads battery voltage, charge percentage and available current through an I2C bus.

## API

| Function | Purpose |
| --- | --- |
| `fuel_gauge.new(options)` | Create a gauge for an I2C bus and selected chip. |
| `gauge:read()` | Return chip, voltage, charge percentage and optional current. |
| `gauge:read_voltage_mv()` | Return battery voltage in millivolts. |
| `gauge:read_current_ma()` | Return current in milliamps; unsupported chips raise an error. |
| `gauge:read_soc()` | Return state of charge as a percentage. |
| `gauge:chip()` | Return the selected chip name. |
| `gauge:address()` | Return the active I2C address. |
| `gauge:close()` | Release the gauge and any owned bus. |
| `fuel_gauge.supported_chips()` | Return the supported chip names. |

## Supported chips

When a request mentions `fuel gauge`, `battery voltage`, `battery current`, or `battery percentage`, use this module by default.

Currently supported chips: **BQ27220**, **MAX17048** (voltage + SOC only, no current).

## How to call
- Import it with `local fuel_gauge = require("lib_fuel_gauge")`
- Create a gauge with `local gauge = fuel_gauge.new({ bus = bus })` (defaults to BQ27220)
- Select a specific chip with `local gauge = fuel_gauge.new({ bus = bus, chip = "max17048" })`
- Read all values with `local sample = gauge:read()`
- Or read one value at a time:
  - `gauge:read_voltage_mv()`
  - `gauge:read_current_ma()` (not available on all chips)
  - `gauge:read_soc()`
- Query the active chip with `gauge:chip()`
- Query the active I2C address with `gauge:address()`
- List supported chips with `fuel_gauge.supported_chips()`
- Call `gauge:close()` when needed

## Options table
| Field      | Type    | Meaning                                              |
|------------|---------|------------------------------------------------------|
| `chip`     | string  | Chip model name, e.g. `"bq27220"`, `"max17048"`     |
| `borrow`   | boolean | Use an initialized board bus by `port`; default `false` |
| `port`     | integer | I2C port number                                      |
| `sda`      | integer | SDA GPIO number                                      |
| `scl`      | integer | SCL GPIO number                                      |
| `freq_hz`  | integer | I2C clock in Hz (default `400000`)                   |
| `frequency`| integer | Alias of `freq_hz`                                   |
| `addr`     | integer | 7-bit I2C address (default depends on chip)          |
| `bus`      | userdata| Existing `i2c` bus handle, recommended               |
| `close_bus`| boolean | Close a bus created from `port`/`sda`/`scl` when `gauge:close()` runs |

For a board-initialized bus, use `fuel_gauge.new({ borrow = true, port = 0, chip = "bq27220" })`; `gauge:close()` closes the gauge without stopping the board bus. The device address must be free. A caller-supplied `bus` remains caller-owned and must be closed after all gauges/devices using it.

Close the gauge when finished. Garbage collection and job exit also clean up unused handles.

## Data format
- `sample.chip` — chip name string
- `sample.voltage_mv`
- `sample.current_ma` (nil when the chip has no current register)
- `sample.soc`

`gauge:read_current_ma()` raises an error when the selected chip has no current register.

## Example
```lua
local fuel_gauge = require("lib_fuel_gauge")
local i2c = require("i2c")

local bus = i2c.borrow(0)
local gauge = fuel_gauge.new({
    bus = bus,
    chip = "bq27220",   -- or "max17048"
})

print("chip:", gauge:chip())
local sample = gauge:read()
print(sample.voltage_mv, sample.current_ma, sample.soc)
gauge:close()
bus:close()
```
