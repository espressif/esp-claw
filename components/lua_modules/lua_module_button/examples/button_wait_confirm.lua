-- Discover an onboard button (or open a GPIO button via args.pin) and wait for one semantic event.
-- Optional args: device (string), pin (integer, fallback if no onboard button), active_level (0 or 1), timeout_ms (integer).
local button = require("button")

local a = type(args) == "table" and args or {}
local timeout_ms = type(a.timeout_ms) == "number" and math.floor(a.timeout_ms) or 15000

local target_device = type(a.device) == "string" and a.device or nil
if not target_device then
    local onboard = button.list()
    if #onboard > 0 then
        target_device = onboard[1].id
    end
end

if target_device then
    print("[button_wait] waiting on board device: " .. target_device)
    local evt, err = button.wait({
        device = target_device,
        events = { "single_click", "double_click", "long_press_start" },
    }, timeout_ms)
    if not evt then
        error("[button_wait] failed: " .. tostring(err and err.message))
    end
    print(string.format("[button_wait] id=%s event=%s pressed_ms=%d", evt.id, evt.event, evt.pressed_time_ms))
    return evt
end

local pin = type(a.pin) == "number" and math.floor(a.pin) or 0
local active_level = type(a.active_level) == "number" and math.floor(a.active_level) or 0
local btn <close> = assert(button.open({
    type = "gpio",
    gpio = pin,
    active_level = active_level,
    long_press_ms = 1500,
}), "failed to open gpio button")

print(string.format("[button_wait] waiting on gpio %d (active_level=%d)", pin, active_level))
local evt, err = btn:wait({ events = { "single_click", "double_click", "long_press_start" } }, timeout_ms)
if not evt then
    error("[button_wait] failed: " .. tostring(err and err.message))
end
print(string.format("[button_wait] id=%s event=%s pressed_ms=%d", evt.id, evt.event, evt.pressed_time_ms))
return evt
