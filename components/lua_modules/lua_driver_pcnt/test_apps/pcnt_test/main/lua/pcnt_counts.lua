local pcnt, time = require("pcnt"), require("time")
local pin = assert(args.pin)
local expected = args.hz * args.window_ms // 1000
local tolerance = expected * args.tolerance_percent // 100

local function count_window(unit)
    unit:clear()
    time.sleep_ms(args.window_ms)
    return unit:get_count()
end

local function assert_near(actual, wanted, what)
    assert(math.abs(actual - wanted) <= tolerance, string.format("%s: count %d, expected %d", what, actual, wanted))
end

assert(not pcall(pcnt.new, { edge_gpio = pin, pos_edge = "bogus" }), "unknown edge action must fail")
assert(not pcall(pcnt.new, { edge_gpio = args.unregistered_pin }), "unregistered GPIO must fail")

local unit = pcnt.new({ edge_gpio = pin, glitch_ns = args.glitch_ns })
unit:start()
assert_near(count_window(unit), expected, "rising edges")
unit:stop()
local frozen = unit:get_count()
time.sleep_ms(args.window_ms)
assert(unit:get_count() == frozen, "a stopped unit must not count")
unit:close()
unit:close()

-- Counting both edges doubles the rate; decreasing on falling edges cancels it out.
unit = pcnt.new({ edge_gpio = pin, neg_edge = "increase" })
unit:start()
assert_near(count_window(unit), expected * 2, "both edges")
unit:close()

unit = pcnt.new({ edge_gpio = pin, neg_edge = "decrease" })
unit:start()
assert(math.abs(count_window(unit)) <= 1, "opposite edge actions must cancel")
unit:close()
return true
