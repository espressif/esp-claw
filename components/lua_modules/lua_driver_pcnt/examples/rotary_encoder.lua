-- Quadrature rotary encoder demo using two PCNT channels on one unit.
-- Args (optional): gpio_a=4, gpio_b=5, samples=30, interval_ms=1000.
local pcnt = require("pcnt")
local time = require("time")

local a = type(args) == "table" and args or {}
local gpio_a = type(a.gpio_a) == "number" and math.floor(a.gpio_a) or 4
local gpio_b = type(a.gpio_b) == "number" and math.floor(a.gpio_b) or 5
local samples = type(a.samples) == "number" and math.floor(a.samples) or 30
local interval_ms = type(a.interval_ms) == "number" and math.floor(a.interval_ms) or 1000

local encoder = nil

local function cleanup()
    if encoder then
        pcall(encoder.stop, encoder)
        pcall(encoder.close, encoder)
        encoder = nil
    end
end

local ok, err = xpcall(function()
    encoder = pcnt.new({
        low_limit = -100,
        high_limit = 100,
        accum_count = true,
        glitch_ns = 1000,
        edge_gpio = gpio_a,
        level_gpio = gpio_b,
        pos_edge = "decrease",
        neg_edge = "increase",
        high_level = "keep",
        low_level = "inverse",
    })

    encoder:add_channel({
        edge_gpio = gpio_b,
        level_gpio = gpio_a,
        pos_edge = "increase",
        neg_edge = "decrease",
        high_level = "keep",
        low_level = "inverse",
    })

    encoder:clear()
    encoder:start()

    for _ = 1, samples do
        print(string.format("encoder count=%d", encoder:get_count()))
        time.sleep_ms(interval_ms)
    end
end, tostring)

cleanup()
if not ok then
    error(err)
end
