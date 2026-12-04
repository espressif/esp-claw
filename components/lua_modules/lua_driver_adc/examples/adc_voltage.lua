-- Measure a voltage on an ADC pin, averaging several samples to reduce noise.
-- args: gpio (ADC-capable pin, default 4), samples (default 16), interval_ms (default 5).
-- ATTEN_DB_12 covers roughly 0..3.1 V on ESP32-S3; use ATTEN_DB_0 for signals below about 1 V.
local adc = require("adc")
local time = require("time")

local a = type(args) == "table" and args or {}
local gpio = type(a.gpio) == "number" and math.floor(a.gpio) or 4
local samples = type(a.samples) == "number" and math.floor(a.samples) or 16
local interval_ms = type(a.interval_ms) == "number" and math.floor(a.interval_ms) or 5
assert(samples >= 1, "samples must be at least 1")

local ch <close> = adc.new(gpio, {atten = adc.ATTEN_DB_12})
-- Without eFuse calibration only raw counts are meaningful.
local calibrated = ch:is_calibrated()
local read = calibrated and ch.read_mv or ch.read_raw

local sum, low, high = 0, math.huge, -math.huge
for _ = 1, samples do
    local value = read(ch)
    sum = sum + value
    low, high = math.min(low, value), math.max(high, value)
    time.sleep_ms(interval_ms)
end

return {
    gpio = gpio,
    unit = calibrated and "mV" or "raw",
    average = sum // samples,
    min = low,
    max = high,
    samples = samples,
}
