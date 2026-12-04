-- Requires CONFIG_CLAW_THREAD_IPC_BENCHMARK, runs only when invoked.
local thread, json = require("thread"), require("json")
local ipc, bench = thread.ipc, assert(thread.benchmark, "enable the thread benchmark in this build")
local script, id = bench.context()
local opts = args or {}
local count = opts.count or 10000
local function await(watch)
    while true do
        local ready = assert(ipc.wait({watch}, 3000))
        if ready[watch] == "terminal" then
            local result = assert(watch:result())
            assert(result.status == "done", json.encode(result))
            return result.value
        end
        assert(ready[watch] == "progress", "echo timed out")
        watch:progress()
    end
end

if opts.echo then
    local rx = ipc.self()
    local tx = assert(ipc.open(opts.parent))
    local buffer = assert(ipc.buffer(opts.size))
    assert(ipc.report_progress("ready"))
    local initial = rx:stats().backing_allocations
    for _ = 1, count do
        if opts.legacy then
            local message = assert(thread.sync.queue_recv(opts.parent .. "i", 3000))
            assert(thread.sync.queue_send(opts.parent .. "o", message, 3000))
        else
            assert(ipc.wait({"inbox"}, 3000).inbox)
            local got = assert(rx:recv_into(buffer))
            assert(tx:send(buffer, got))
        end
    end
    local stats = rx:stats()
    return {peak=stats.peak_queued, backing_allocations=stats.backing_allocations-initial}
end

if opts.mode then
    local mode, size = opts.mode, opts.size
    local message = string.rep("Z", size)
    if mode == "c_to_c" then return bench.c_to_c(count, size) end
    local legacy = mode == "thread_sync"
    if legacy then
        for _, suffix in ipairs({"i", "o"}) do
            assert(thread.sync.queue_create(id .. suffix, {depth=1, item_size=size}))
        end
    end
    local start = bench.clock_us()
    local child = assert(thread.start(script, {echo=true, parent=id, size=size, count=count, legacy=legacy},
        {inbox={depth=1, item_size=size}, watch=true, timeout_ms=0}))
    local watch = child.watch
    assert(ipc.wait({watch}, 3000)[watch] == "progress")
    assert(watch:progress() == "ready")
    local cold = (bench.clock_us() - start) & 0x7fffffff
    local tx = assert(ipc.open(child.job_id))
    local rx = ipc.self()
    local before = rx:stats().backing_allocations
    local result
    if mode == "c_to_lua" then
        result = bench.c_to_lua(count, message, tx)
    else
        local samples = bench.sampler(count)
        local scratch = assert(ipc.buffer(size))
        for _ = 1, count do
            samples:begin()
            if legacy then
                assert(thread.sync.queue_send(id .. "i", message, 3000))
                assert(thread.sync.queue_recv(id .. "o", 3000) == message)
            else
                assert(tx:send(message))
                assert(ipc.wait({"inbox"}, 3000).inbox)
                assert(rx:recv_into(scratch) == size)
            end
            samples:finish()
        end
        result = samples:summary()
    end
    local echo = await(watch)
    result.peak_queued = echo.peak
    if not legacy then result.backing_allocations = rx:stats().backing_allocations - before + echo.backing_allocations end
    result.cold_us = cold
    if legacy then
        result.backing_allocations = bench.legacy_allocations(id .. "i") + bench.legacy_allocations(id .. "o")
        assert(thread.sync.queue_delete(id .. "i"))
        assert(thread.sync.queue_delete(id .. "o"))
        result.peak_queued = 1
    end
    return result
end

local rows = {}
for _, size in ipairs({32, 512}) do
    for _, mode in ipairs({"c_to_c","c_to_lua","lua_to_lua","thread_sync"}) do
        local receipt, err = thread.start(script, {size=size, count=count, mode=mode},
            {inbox={depth=1, item_size=size}, watch=true, timeout_ms=0})
        assert(receipt, mode .. " admission: " .. json.encode(err or {}))
        local result
        repeat
            local ready = assert(ipc.wait({receipt.watch}, 60000))
            assert(ready[receipt.watch], "benchmark timed out")
            if ready[receipt.watch] == "terminal" then
                local snapshot = assert(receipt.watch:result())
                assert(snapshot.status == "done", json.encode(snapshot))
                result = snapshot.value
            else receipt.watch:progress() end
        until result
        result.mode, result.bytes = mode, size
        if mode == "c_to_c" then result.peak_queued = 1 end
        rows[#rows + 1] = result
        print(json.encode(result))
    end
end
return rows
