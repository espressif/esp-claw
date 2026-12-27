-- XIAO ESP32S3 Sense, CONFIG_CLAW_THREAD_IPC_BENCHMARK=y, two camera buffers, timeout_ms=0.
-- Times 640x480 JPEG capture natively, then across Lua jobs: fps, peak borrowed buffers, returned frames.
local thread, camera, image = require("thread"), require("camera"), require("image")
local ipc, bench = thread.ipc, assert(thread.benchmark)
local script = bench.context()
local opts = args or {}
if opts.consumer then
    local released = 0
    while true do
        local ready = assert(ipc.wait({"inbox","cancel"}))
        if ready.inbox then
            local frame <close> = assert(image.receive_frame())
            local info = frame:info()
            assert(info.valid and info.width == 640 and info.height == 480 and info.bytes > 0)
            frame:release()
            released = released + 1
            assert(ipc.report_progress(released))
        elseif ready.cancel then return released end
    end
end
local dev = assert(camera.list_devices()[1]).path
local format = {width = 640, height = 480, format = {"JPEG"}, buffers = 2, policy = "fifo", settle = 0}
local cam <close> = assert(camera.open(dev, format))
local info = cam:info()
assert(info.width == 640 and info.height == 480 and info.format == "JPEG")
local seconds = opts.seconds or 600
local single_start = bench.clock_us()
local single_frames = 0
while ((bench.clock_us() - single_start) & 0x7fffffff) < seconds * 1000000 do
    local frame <close> = assert(cam:read(1000))
    frame:release()
    single_frames = single_frames + 1
end
local single_elapsed = (bench.clock_us() - single_start) & 0x7fffffff
local native = single_elapsed > 0 and (single_frames * 1000000.0 / single_elapsed) or 0.0
local child = assert(thread.start(script, {consumer = true}, {inbox = {depth = 2, item_size = 8}, watch = true, timeout_ms = 0}))
local tx, w = assert(ipc.open(child.job_id)), child.watch
local start = bench.clock_us()
local sent, released, peak = 0, 0, 0
while ((bench.clock_us() - start) & 0x7fffffff) < seconds * 1000000 do
    if sent - released >= 2 then
        assert(ipc.wait({w}, 3000)[w] == "progress")
        released = assert(w:progress())
    else
        local frame <close> = assert(cam:read(1000))
        peak = math.max(peak, cam:info().borrowed_frames)
        assert(frame:send(tx))
        assert(not frame:info().valid)
        sent = sent + 1
    end
end
local elapsed = (bench.clock_us() - start) & 0x7fffffff
cam:close()
assert(ipc.request_cancel(child.job_id))
while ipc.wait({w}, 3000)[w] == "progress" do w:progress() end
local result = assert(w:result())
assert(result.status == "done" and result.value == sent)
local cam2 <close> = assert(camera.open(dev, format))
assert(cam2:info().borrowed_frames == 0)
local orphan = assert(thread.start(script, {consumer = true}, {inbox = true, watch = true}))
local stale = assert(ipc.open(orphan.job_id))
assert(thread.stop(orphan.job_id))
assert(ipc.wait({orphan.watch}, 3000)[orphan.watch] == "terminal")
orphan.watch:result()
local last <close> = assert(cam2:read(1000))
local ok, err = last:send(stale)
assert(not ok and err.code == "closed" and last:info().valid)
cam2:close()
last:release()
local cam3 <close> = assert(camera.open(dev, format))
assert(cam3:info().borrowed_frames == 0)
cam3:close()
local stats = {
    native_fps = native, ipc_fps = sent * 1.0 / elapsed * 1000000,
    sent = sent, returned = result.value, peak_borrowed = peak,
}
assert(peak <= 2 and stats.ipc_fps >= 10, require("json").encode(stats))
return stats
