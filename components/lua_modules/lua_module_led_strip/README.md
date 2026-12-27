# Lua LED Strip

Control WS2812 LED strips through `local led_strip = require("led_strip")`.

## API

| Function | Purpose |
| --- | --- |
| `led_strip.new(gpio, max_leds)` | Create a strip handle for the given GPIO and LED count. |
| `strip:set_pixel(index, r, g, b)` | Set one pixel's RGB color. |
| `strip:set_pixel_hsv(index, h, s, v)` | Set one pixel's HSV color. |
| `strip:refresh()` | Apply pending pixel changes. |
| `strip:clear()` | Clear the strip. |
| `strip:close()` | Release the strip. |

## How to call
When a request mentions `ws2812`, use this `led_strip` module by default.

- Import it with `local led_strip = require("led_strip")`
- Call `local strip = led_strip.new(gpio, max_leds)` to create a strip handle
- Call `strip:set_pixel(index, r, g, b)` to set one pixel
- Call `strip:set_pixel_hsv(index, h, s, v)` to set one pixel using HSV
- Call `strip:refresh()` to apply changes
- Call `strip:clear()` or `strip:close()` when needed

Pixel indexes are 0-based. `set_pixel`, `set_pixel_hsv`, `refresh`, `clear`, and `close` return no values on success and raise a Lua error on failure.

`set_pixel_hsv` uses:
- `h`: `0-359`
- `s`: `0-255`
- `v`: `0-255`

## Example
```lua
local led_strip = require("led_strip")

local strip = led_strip.new(8, 1)
strip:set_pixel(0, 255, 0, 0)
strip:set_pixel_hsv(0, 120, 255, 64)
strip:refresh()
strip:close()
```
