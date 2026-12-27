-- Fade an LED in and out with LEDC PWM, then release the channel even if a step fails.
-- args: gpio (default 4), frequency_hz (default 5000), cycles (default 2), steps (default 20), step_ms (default 20).
local ledc = require("ledc")
local time = require("time")

local a = type(args) == "table" and args or {}
local gpio = type(a.gpio) == "number" and math.floor(a.gpio) or 4
local frequency_hz = type(a.frequency_hz) == "number" and math.floor(a.frequency_hz) or 5000
local cycles = type(a.cycles) == "number" and math.floor(a.cycles) or 2
local steps = type(a.steps) == "number" and math.floor(a.steps) or 20
local step_ms = type(a.step_ms) == "number" and math.floor(a.step_ms) or 20

local pwm = ledc.new({gpio = gpio, frequency_hz = frequency_hz, duty_percent = 0})

local ok, result = pcall(function()
    pwm:start()
    for _ = 1, cycles do
        for i = 0, steps do
            pwm:set_duty(100 * i / steps)
            time.sleep_ms(step_ms)
        end
        for i = steps, 0, -1 do
            pwm:set_duty(100 * i / steps)
            time.sleep_ms(step_ms)
        end
    end
    local info = pwm:get_info()
    return {gpio = info.gpio, frequency = info.frequency, resolution = info.resolution, cycles = cycles}
end)
pcall(pwm.stop, pwm)
pwm:close()
if not ok then
    error(result)
end
return result
