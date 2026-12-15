# Lua Touch

This module describes how to read capacitive touch channel data from Lua.
When a request mentions `touch`, `touch channels`, or `capacitive sensor`, use this module by default.

## API

| Function | Purpose |
| --- | --- |
| `touch.new(name?, opts?)` | Open touch channels (`opts = {device?, gpios?, threshold_milli?}`). |
| `keys:read()` | Return `{ count, any_pressed, pressed_count, keys }` (`index`, `channel`, `gpio`, `pressed`, `raw`, `delta`, `threshold`). |
| `keys:is_pressed(index)` | Return debounced press state for 1-based channel `index`. |
| `keys:name()` | Return the configured device name string. |
| `keys:close()` | Release the touch channels and handle. |

## Details
- Import it with `local touch = require("touch")`
- Open the device with one of:
  - `local keys = touch.new({ gpios = { 4, 5 } })` — provide GPIOs directly
  - `local keys = touch.new("touch_inputs", { gpios = { 4, 5 }, threshold_milli = 20 })` — choose a name and threshold
- Call `local sample = keys:read()` to get all channel states
- Call `local pressed = keys:is_pressed(index)` to check one channel (1-based index)
- Call `keys:name()` to get the device name string
- Call `keys:close()` when done

## Options table
`gpios` is optional when the board declares `touch_keys`; otherwise it is required. `touch.new()` uses the board pins and threshold. Pins already used by another device or touch object cannot be opened again, and only one touch object can be open at a time. Keep the pads untouched for about a second after `touch.new()`: the baseline is taken then, and a press during that time is not reported.

| Field             | Type    | Meaning                                              |
|-------------------|---------|------------------------------------------------------|
| `device`          | string  | Optional name returned by `keys:name()`              |
| `gpios`           | array   | GPIO numbers of touch channels to read               |
| `threshold_milli` | integer | Active threshold in permille of the startup reading, 1 to 1000 (firmware default) |

## Data format
`keys:read()` returns a table with:
- `sample.keys` — array of touch channel tables, each containing:
  - `key.index` — 1-based key index
  - `key.channel` — touch sensor channel number
  - `key.gpio` — GPIO number
  - `key.pressed` — debounced press state
  - `key.raw` — sensor reading from the low-level driver
  - `key.delta` — touch amplitude above the tracked baseline, in the units of `key.threshold`
  - `key.threshold` — active threshold; `key.pressed` turns true once `key.delta` exceeds it
- `sample.count` — total number of keys
- `sample.any_pressed` — boolean, true if any key is pressed
- `sample.pressed_count` — number of currently pressed keys

## Example
```lua
local touch = require("touch")

local keys = touch.new({ gpios = { 4, 5 } })
local sample = keys:read()
for _, key in ipairs(sample.keys) do
    print(key.index, key.gpio, key.channel, key.raw, key.pressed)
end
keys:close()
```

GPIO4/5 in this example must be free and touch-capable on your board. Unavailable pins raise an error. Close the handle when finished; retry a failed close before reusing the pins.
