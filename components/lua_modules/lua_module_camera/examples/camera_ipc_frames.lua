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
local format = {width=640,height=480,format={"JPEG"}}
assert(camera.open(dev,format))
local info = camera.info()
assert(info.width==640 and info.height==480 and info.pixel_format=="JPEG")
local seconds = opts.seconds or 600
local native = camera.benchmark_capture(seconds)
local child = assert(thread.start(script,{consumer=true},{inbox={depth=2,item_size=8},watch=true,timeout_ms=0}))
local tx, w = assert(ipc.open(child.job_id)), child.watch
local start = bench.clock_us()
local sent, released, peak = 0, 0, 0
while ((bench.clock_us()-start) & 0x7fffffff) < seconds*1000000 do
    if sent-released >= 2 then
        assert(ipc.wait({w},3000)[w]=="progress")
        released = assert(w:progress())
    else
        local frame <close> = camera.get_frame(1000)
        peak = math.max(peak,camera.info().borrowed_frames)
        assert(frame:send(tx))
        assert(not frame:info().valid)
        sent = sent+1
    end
end
local elapsed = (bench.clock_us()-start) & 0x7fffffff
assert(camera.close())
assert(ipc.request_cancel(child.job_id))
while ipc.wait({w},3000)[w]=="progress" do w:progress() end
local result = assert(w:result())
assert(result.status=="done" and result.value==sent)
assert(camera.open(dev,format) and camera.info().borrowed_frames==0)
local orphan = assert(thread.start(script,{consumer=true},{inbox=true,watch=true}))
local stale = assert(ipc.open(orphan.job_id))
assert(thread.stop(orphan.job_id))
assert(ipc.wait({orphan.watch},3000)[orphan.watch]=="terminal")
orphan.watch:result()
local last <close> = camera.get_frame(1000)
local ok, err = last:send(stale)
assert(not ok and err.code=="closed" and last:info().valid)
assert(camera.close())
last:release()
assert(camera.open(dev,format) and camera.info().borrowed_frames==0 and camera.close())
local stats = {native_fps=native, ipc_fps=sent*1.0/elapsed*1000000,
               sent=sent, returned=result.value, peak_borrowed=peak}
assert(peak <= 2 and stats.ipc_fps >= 10, require("json").encode(stats))
return stats
