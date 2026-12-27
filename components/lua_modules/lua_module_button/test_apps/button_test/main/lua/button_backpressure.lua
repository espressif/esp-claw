local button = require("button")
local time = require("time")

local btn <close> = assert(button.open({
    type = "mock",
    name = "k_bp",
    short_press_ms = 60,
    long_press_ms = 90,
}))

local w <close> = assert(btn:watch({ queue_size = 4 }))

-- Hold long enough to generate many long_press_hold events (> capacity 4), then release.
assert(btn:set_level(true))
time.sleep_ms(320)
assert(btn:set_level(false))
time.sleep_ms(30)

local st = w:stats()
assert(st.capacity == 4)
assert(st.dropped > 0, "expected dropped > 0 under backpressure")

local events = w:drain()
assert(#events <= 4 and #events > 0)
local has_long_up = false
local has_end = false
for _, ev in ipairs(events) do
    if ev.event == "long_press_up" then
        has_long_up = true
    elseif ev.event == "press_end" then
        has_end = true
    end
end
assert(has_long_up and has_end, "critical terminal events were dropped")
print("button_backpressure PASS")
