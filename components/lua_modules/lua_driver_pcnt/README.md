# Lua PCNT

This module provides pulse counting from Lua.

## API

| Function | Purpose |
| --- | --- |
| `pcnt.new(opts)` | Create a pulse counter unit handle. |
| `unit:add_channel(opts)` | Add a channel before `start()`. |
| `unit:start()` | Start counting pulses. |
| `unit:get_count()` | Return the current pulse count as an integer. |
| `unit:clear()` | Reset the counter to zero. |
| `unit:stop()` | Stop counting pulses. |
| `unit:close()` | Release the unit and GPIO resources. |

## Details
- Import it with `local pcnt = require("pcnt")`
- Create a unit with `local unit = pcnt.new({ edge_gpio = 4 })`
- Start counting with `unit:start()`
- Read the current count with `unit:get_count()`
- Clear the counter with `unit:clear()`
- Stop counting with `unit:stop()`
- Release resources with `unit:close()`

## Config table
- `low_limit`: optional, defaults to `-32768`
- `high_limit`: optional, defaults to `32767`
- `accum_count`: optional, defaults to `false`
- `glitch_ns`: optional glitch filter width in nanoseconds
- `edge_gpio`: optional edge input GPIO for the first channel
- `level_gpio`: optional level input GPIO for the first channel
- `pos_edge`: optional, one of `"hold"`, `"increase"`, `"decrease"`, defaults to `"increase"`
- `neg_edge`: optional, one of `"hold"`, `"increase"`, `"decrease"`, defaults to `"hold"`
- `high_level`: optional, one of `"keep"`, `"inverse"`, `"hold"`, defaults to `"keep"`
- `low_level`: optional, one of `"keep"`, `"inverse"`, `"hold"`, defaults to `"keep"`
- `invert_edge`: optional, defaults to `false`
- `invert_level`: optional, defaults to `false`

Additional channels can be added before `start()` with `unit:add_channel(opts)`, using the same channel fields.

## Example
```lua
local pcnt = require("pcnt")
local time = require("time")

local unit = pcnt.new({
    edge_gpio = 4,
    glitch_ns = 1000,
})

unit:start()
time.sleep_ms(1000)
print("count", unit:get_count())
unit:clear()
unit:stop()
unit:close()
```

## Return values
- `pcnt.new(opts)` returns a unit object.
- `unit:add_channel(opts)`, `unit:start()`, `unit:stop()`, `unit:clear()`, and `unit:close()` return no values on success and raise a Lua error on failure.
- `unit:get_count()` returns the current count as an integer.

Use free GPIOs suitable for the connected hardware. Occupied or unavailable resources raise an error. If `close()` fails, retry it before reusing the resources.
