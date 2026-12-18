local gpio, runtime, time = require("gpio"), require("runtime"), require("time")
local pin = assert(args.pin)
local key = "gpio:" .. pin

-- Wait for the holder job's claim instead of guessing how long it takes to start.
local held = false
for _ = 1, args.polls do
    local rows = assert(runtime.resources(key))
    if rows[1] and not rows[1].available then
        held = true
        break
    end
    time.sleep_ms(args.poll_ms)
end
assert(held, "holder never claimed " .. key)
assert(not pcall(gpio.set_direction, pin, "input"), "a pin owned by another job must be refused")
return true
