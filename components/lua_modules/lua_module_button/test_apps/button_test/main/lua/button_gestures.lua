local button = require("button")
local json = require("json")
local time = require("time")

local btn <close> = assert(button.open({
    type = "mock",
    name = "k_gesture",
    short_press_ms = 80,
    long_press_ms = { 120, 260 },
    multi_clicks = { 3 },
}))

local info = btn:info()
assert(info.id == "k_gesture" and info.kind == "mock")
assert(btn:is_pressed() == false)

local w <close> = assert(btn:watch({ queue_size = 32 }))

local function tap(down_ms, up_ms)
    assert(btn:set_level(true))
    time.sleep_ms(down_ms)
    assert(btn:is_pressed() == true)
    assert(btn:set_level(false))
    time.sleep_ms(up_ms)
end

-- 1) Single click
tap(25, 110)
local events = w:drain()
local seen = {}
for _, ev in ipairs(events) do
    seen[ev.event] = ev
    assert(type(ev.id) == "string" and ev.id == "k_gesture")
    assert(type(ev.seq) == "number" and ev.seq > 0)
    local encoded = json.encode(ev)
    assert(type(encoded) == "string")
end
assert(seen.press_down and seen.press_up and seen.single_click and seen.press_end)
assert(seen.single_click.repeat_count == 1)

-- 2) Double click
tap(25, 30)
tap(25, 110)
events = w:drain()
seen = {}
for _, ev in ipairs(events) do
    seen[ev.event] = ev
end
assert(seen.double_click and seen.double_click.repeat_count == 2)

-- 3) Triple click (multiple_click with clicks=3)
tap(25, 30)
tap(25, 30)
tap(25, 110)
events = w:drain()
seen = {}
for _, ev in ipairs(events) do
    seen[ev.event] = ev
end
assert(seen.multiple_click, "missing multiple_click")
assert(seen.multiple_click.clicks == 3)
assert(seen.multiple_click.repeat_count == 3)

-- 4) Multi-tier long press (120ms and 260ms)
assert(btn:set_level(true))
time.sleep_ms(160)
time.sleep_ms(150)
assert(btn:set_level(false))
time.sleep_ms(30)

events = w:drain()
local starts = {}
local long_up = nil
local got_hold = false
for _, ev in ipairs(events) do
    if ev.event == "long_press_start" then
        starts[#starts + 1] = ev.threshold_ms
    elseif ev.event == "long_press_up" then
        long_up = ev
    elseif ev.event == "long_press_hold" then
        got_hold = true
        assert(ev.hold_count >= 1)
    end
end
assert(#starts == 2, "expected 2 long_press_start tiers, got " .. tostring(#starts))
assert(starts[1] == 120 and starts[2] == 260)
assert(got_hold, "expected long_press_hold")
assert(long_up and long_up.threshold_ms == 260)

-- 5) Dynamic set_timing update
assert(btn:set_timing({ long_press_ms = 100 }))
assert(btn:set_level(true))
time.sleep_ms(140)
assert(btn:set_level(false))
time.sleep_ms(30)

events = w:drain()
local updated_start = nil
for _, ev in ipairs(events) do
    if ev.event == "long_press_start" then
        updated_start = ev
    end
end
assert(updated_start and updated_start.threshold_ms == 100)
print("button_gestures PASS")
