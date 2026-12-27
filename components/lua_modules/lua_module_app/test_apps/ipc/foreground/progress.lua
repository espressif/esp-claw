local ipc, lvgl, bench = require("thread").ipc, require("lvgl"), require("thread").benchmark
local timer_sources, click = {}, {target=args.target, event="clicked"}
local peak_kib = 0
local start = bench.clock_us()
for n = 1, args.seconds * 100 do
    local remaining = n * 10000 - ((bench.clock_us() - start) & 0x7fffffff)
    if remaining > 0 then ipc.wait(timer_sources, (remaining + 999) // 1000) end
    assert(ipc.report_progress(n))
    if n % 10 == 0 then assert(lvgl.dispatch_event(click)) end
    if n % 1000 == 0 then peak_kib = math.max(peak_kib, collectgarbage("count")) end
end
return {updates=args.seconds * 100, sampled_peak_kib=peak_kib}
