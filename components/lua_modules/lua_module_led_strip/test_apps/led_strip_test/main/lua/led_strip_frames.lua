local led_strip = require("led_strip")
local pin, leds = assert(args.pin), assert(args.leds)

assert(not pcall(led_strip.new, args.unregistered_pin, leds), "unregistered GPIO must fail")

local strip = led_strip.new(pin, leds)
assert(not pcall(strip.set_pixel, strip, leds, 1, 2, 3), "index past the last LED must fail")
assert(not pcall(strip.set_pixel_hsv, strip, 0, 0, 256, 0), "saturation above 255 must fail")

-- Two frames: refresh() sends the pixels, clear() sends zeros.
strip:set_pixel(0, 255, 0, 0)
strip:set_pixel_hsv(leds - 1, 120, 255, 64)
strip:refresh()
strip:clear()

strip:close()
strip:close()
assert(not pcall(strip.refresh, strip), "closed handle must raise")
return true
