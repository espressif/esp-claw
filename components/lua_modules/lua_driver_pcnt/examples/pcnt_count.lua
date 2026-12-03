-- Count pulses on a GPIO for a fixed window, for example from a flow meter or a tachometer.
-- args: edge_gpio (default 4), window_ms (default 1000).
local pcnt = require("pcnt")
local time = require("time")

local a = type(args) == "table" and args or {}
local edge_gpio = type(a.edge_gpio) == "number" and math.floor(a.edge_gpio) or 4
local window_ms = type(a.window_ms) == "number" and math.floor(a.window_ms) or 1000

local unit = pcnt.new({
    edge_gpio = edge_gpio,
    glitch_ns = 1000,
})

local ok, result = pcall(function()
    unit:start()
    time.sleep_ms(window_ms)
    local count = unit:get_count()
    unit:clear()
    return {gpio = edge_gpio, window_ms = window_ms, count = count, hz = count * 1000 // window_ms}
end)
pcall(unit.stop, unit)
unit:close()
if not ok then
    error(result)
end
return result
