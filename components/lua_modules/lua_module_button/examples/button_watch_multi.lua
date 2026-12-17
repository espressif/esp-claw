-- Watch multiple buttons alongside a periodic timer using wait.any().
-- Optional args: gpio_a (integer, default 0), gpio_b (integer, default 4), active_level (0/1, default 0), duration_ms (integer, default 15000).
local button = require("button")
local time = require("time")
local wait = require("wait")

local a = type(args) == "table" and args or {}
local function int_arg(k, fallback)
    return type(a[k]) == "number" and math.floor(a[k]) or fallback
end

local gpio_a = int_arg("gpio_a", 0)
local gpio_b = int_arg("gpio_b", 4)
local active_level = int_arg("active_level", 0)
local duration_ms = int_arg("duration_ms", 15000)

local btn_a <close> = assert(button.open({
    type = "gpio",
    name = "key_a",
    gpio = gpio_a,
    active_level = active_level,
    multi_clicks = { 3 },
}))

local btn_b <close> = assert(button.open({
    type = "gpio",
    name = "key_b",
    gpio = gpio_b,
    active_level = active_level,
    long_press_ms = { 1000, 3000 },
}))

local watcher <close> = assert(button.watch({
    buttons = { btn_a, btn_b },
    events = { "single_click", "double_click", "multiple_click", "long_press_start", "long_press_up" },
}))
local tick <close> = assert(time.periodic(1000))

local start_ms = time.millis()
while time.elapsed_ms(start_ms) < duration_ms do
    local rem = math.max(1, duration_ms - time.elapsed_ms(start_ms))
    local ready = wait.any({ watcher, tick }, math.min(1000, rem))
    if ready[watcher] then
        for _, evt in ipairs(watcher:drain()) do
            print(string.format("[button_watch] id=%s event=%s seq=%d", evt.id, evt.event, evt.seq))
        end
    end
    if ready[tick] then
        tick:wait(0)
    end
end
