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

-- Object-oriented handle API with initial latch, toggle, info, and <close>.
assert(not pcall(gpio.new, pin, { bogus = true }))
do
    local p <close> = gpio.new(pin, { mode = "input_output", pull = "none", level = 1 })
    assert(p:get_level() == 1, "initial latched output level mismatch")
    assert(p:toggle() == 0 and p:get_level() == 0, "toggle high->low mismatch")
    assert(p:toggle() == 1 and p:get_level() == 1, "toggle low->high mismatch")
    local info = p:info()
    assert(info.pin == pin and info.mode == "input_output" and info.intr == "none" and not info.closed)
    assert(not pcall(p.wait_event, p, 10), "wait_event requires intr ~= 'none'")
end
gpio.set_direction(pin, "input")
gpio.close(pin)
return true
