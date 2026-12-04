local gpio = require("gpio")
local pin = assert(args.pin)

-- An input_output pin reads back the level it drives.
gpio.set_direction(pin, "input_output")
for _, level in ipairs({ 1, 0, 1 }) do
    gpio.set_level(pin, level)
    assert(gpio.get_level(pin) == level, "readback mismatch at level " .. level)
end
gpio.set_direction(pin, "input_output_od")
gpio.set_level(pin, 0)
assert(gpio.get_level(pin) == 0, "open drain low must read back low")

assert(not pcall(gpio.set_direction, pin, "bogus"))
assert(not pcall(gpio.set_direction, args.invalid_pin, "output"))
assert(not pcall(gpio.set_level, pin, "high"))

gpio.close(pin)
gpio.close(pin)
return true
