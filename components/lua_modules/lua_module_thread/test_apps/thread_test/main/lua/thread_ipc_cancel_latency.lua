-- Requires CONFIG_CLAW_THREAD_IPC_BENCHMARK; args.count sets the number of samples.
local thread = require("thread")
local ipc, clock = thread.ipc, thread.benchmark.clock_us
local script = thread.benchmark.context()
if args and args.worker then
    assert(ipc.report_progress("waiting"))
    assert(ipc.wait({"cancel"}).cancel)
    return clock()
end
local samples = {}
for i = 1, (args and args.count or 100) do
    local child = assert(thread.start(script, {worker=true}, {watch=true}))
    local w = child.watch
    assert(ipc.wait({w}, 2000)[w] == "progress" and w:progress() == "waiting")
    ipc.wait({}, 10) -- Let the child enter the blocking wait before timing.
    local start = clock()
    assert(ipc.request_cancel(child.job_id))
    assert(ipc.wait({w}, 2000)[w] == "terminal")
    local status = assert(w:result())
    assert(status.status == "done")
    samples[i] = (status.value - start) & 0x7fffffff
end
table.sort(samples)
return {samples=#samples, p50_us=samples[math.ceil(#samples*.50)], p99_us=samples[math.ceil(#samples*.99)]}
