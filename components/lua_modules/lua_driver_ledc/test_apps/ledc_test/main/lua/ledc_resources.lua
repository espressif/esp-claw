local ledc = require("ledc")
local hz = assert(args.hz)

assert(not pcall(ledc.new, { gpio = args.pin_a }), "frequency_hz is required")
assert(not pcall(ledc.new, { gpio = args.pin_a, frequency_hz = hz, duty_percent = 150 }), "duty above 100 must fail")
assert(not pcall(ledc.new, { gpio = args.pin_a, frequency_hz = hz, duty_percent = 0 / 0 }), "NaN duty must fail")
assert(not pcall(ledc.new, { gpio = args.unregistered_pin, frequency_hz = hz }), "unregistered GPIO must fail")

-- Equal settings share the only registered timer, which then refuses frequency changes.
local a = ledc.new({ gpio = args.pin_a, frequency_hz = hz })
local b = ledc.new({ gpio = args.pin_b, frequency_hz = hz })
local info_a, info_b = a:get_info(), b:get_info()
assert(info_a.timer == info_b.timer and info_a.channel ~= info_b.channel, "handles must share a timer on distinct channels")
assert(info_b.timer_ref_count == 2, "shared timer must count both handles")
assert(not pcall(a.set_frequency, a, hz * 2), "shared timer frequency must be locked")
assert(not pcall(ledc.new, { gpio = args.unregistered_pin, frequency_hz = hz * 2 }), "no timer may be left")

b:close()
a:set_frequency(hz * 2)
assert(math.abs(a:get_info().frequency - hz * 2) <= hz * 2 // 100, "frequency change must reach the timer")
-- Duty changes on a stopped handle stay pending until start().
local idle_duty = a:get_info().duty
a:set_duty(25)
local info = a:get_info()
assert(info.duty == idle_duty, "stopped handle must not report a pending duty")
a:start()
-- The hardware latches a new duty at the next PWM period.
require("time").sleep_ms(args.latch_ms)
info = a:get_info()
assert(info.duty == (1 << info.resolution) // 4, string.format("duty count %d must follow duty_percent (resolution %d)", info.duty, info.resolution))

a:set_duty(100)
require("time").sleep_ms(args.latch_ms)
assert(a:get_info().duty > 0, "100% duty must remain non-zero")
a:stop(1)
assert(not pcall(a.set_duty, a, -1))
assert(not pcall(a.set_duty, a, 0 / 0))

a:close()
a:close()
assert(not pcall(a.get_info, a), "closed handle must raise")

-- High frequency selects a suitable lower bit resolution automatically.
do
    local hf <close> = ledc.new({ gpio = args.pin_a, frequency_hz = 200000, duty_percent = 50, output_invert = true })
    local hf_info = hf:info()
    assert(hf_info.resolution < 14 and hf_info.resolution >= 1, "auto resolution should scale down at 200 kHz")
    assert(hf_info.output_invert == true)
    hf:start()
    hf:set_duty(25)
end
return true
