local adc = require("adc")
local ADC_GPIO = assert(args.gpio)

assert(adc.ATTEN_DB_0 == 0)
assert(adc.ATTEN_DB_12 == 3)
assert(adc.BITWIDTH_DEFAULT == 0)
assert(not pcall(adc.new, args.unregistered_gpio), "unregistered GPIO must fail")

local ch = adc.new(ADC_GPIO)
assert(not pcall(adc.new, ADC_GPIO, { atten = -1 }))
assert(not pcall(adc.new, ADC_GPIO, { bitwidth = 8 }))
assert(not pcall(adc.new, ADC_GPIO, { unknown = true }))
assert(not pcall(adc.new, ADC_GPIO, { [1] = adc.ATTEN_DB_0 }))
assert(not pcall(adc.new, ADC_GPIO, {}, adc.BITWIDTH_DEFAULT))

local config = ch:get_config()
assert(config.gpio == ADC_GPIO)
assert(config.unit >= 1)
assert(config.channel >= 0)
assert(config.atten == adc.ATTEN_DB_0)
assert(config.bitwidth > 0)
assert(type(ch:is_calibrated()) == "boolean")
assert(not pcall(adc.new, ADC_GPIO))
assert(not pcall(adc.new, ADC_GPIO, { atten = adc.ATTEN_DB_12 }))

local last_raw = 0
for _ = 1, args.samples do
    local raw = ch:read_raw()
    assert(raw >= 0 and raw < (1 << config.bitwidth), "raw sample out of range: " .. raw)
    last_raw = raw
end

local calibrated = ch:is_calibrated()
local mv_ok, mv_or_err = pcall(ch.read_mv, ch)
local raw_mv_ok, raw_mv_or_err = pcall(ch.raw_to_mv, ch, last_raw)
if calibrated then
    assert(mv_ok, tostring(mv_or_err))
    assert(type(mv_or_err) == "number")
    assert(raw_mv_ok, tostring(raw_mv_or_err))
    assert(type(raw_mv_or_err) == "number")
else
    assert(not mv_ok)
    assert(string.find(mv_or_err, "calibration unavailable", 1, true))
    assert(not raw_mv_ok)
    assert(string.find(raw_mv_or_err, "calibration unavailable", 1, true))
end

ch:close()
ch:close()
assert(not pcall(ch.read_raw, ch))

local configured = adc.new(ADC_GPIO, {
    atten = adc.ATTEN_DB_0,
    bitwidth = adc.BITWIDTH_DEFAULT,
})
local configured_config = configured:get_config()
assert(configured_config.atten == adc.ATTEN_DB_0)
assert(configured_config.bitwidth == config.bitwidth)
configured:close()

do
    local scoped <close> = adc.new(ADC_GPIO)
    assert(scoped:get_config().gpio == ADC_GPIO)
end

local reopened = adc.new(ADC_GPIO)
reopened:close()
return true
