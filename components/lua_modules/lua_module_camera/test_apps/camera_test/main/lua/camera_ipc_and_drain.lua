local camera = require("camera")
local cam_mock = require("cam_mock")
local image = require("image")
local thread = require("thread")
local time = require("time")
local ipc = thread.ipc

local opts = args or {}

if opts.consumer then
    local held = {}
    local count = 0
    while true do
        local ready = assert(ipc.wait({"inbox", "cancel"}))
        if ready.inbox then
            local frame = assert(image.receive_frame())
            local info = frame:info()
            assert(info.valid and info.bytes > 0)
            local seq = cam_mock.frame_seq(frame)
            assert(seq >= 1)
            count = count + 1
            if opts.hold then
                held[#held + 1] = frame
            else
                frame:release()
            end
            assert(ipc.report_progress(count))
        elseif ready.cancel then
            for i = 1, #held do
                held[i]:release()
            end
            return count
        end
    end
end

local script = assert(opts.script, "missing script path")
cam_mock.set_interval_ms("/dev/video2", 2)

-- Case 1: Hold both buffers across IPC, verify close() enters DRAINING until released.
local cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
local worker = assert(thread.start(script, { consumer = true, hold = true }, {
    inbox = { depth = 2, item_size = 8 },
    watch = true,
    timeout_ms = 0,
}))
local tx, watch = assert(ipc.open(worker.job_id)), worker.watch

local f1 = assert(cam:read(1000))
local seq1 = cam_mock.frame_seq(f1)
local f2 = assert(cam:read(1000))
local seq2 = cam_mock.frame_seq(f2)
assert(seq2 == seq1 + 1)
assert(cam:info().borrowed_frames == 2)

assert(f1:send(tx))
assert(not f1:info().valid)
assert(f2:send(tx))
assert(not f2:info().valid)

local reported = 0
while reported < 2 do
    assert(ipc.wait({watch}, 3000)[watch] == "progress")
    reported = assert(watch:progress())
end
assert(cam:info().borrowed_frames == 2)

cam:close()
local during_drain, drain_err = camera.open("/dev/video2", { buffers = 2, settle = 0 })
assert(during_drain == nil and drain_err and drain_err.code == "busy")
assert(cam_mock.stats().active_fds == 1)

assert(ipc.request_cancel(worker.job_id))
while true do
    local ev = ipc.wait({watch}, 3000)[watch]
    if ev == "progress" then
        watch:progress()
    elseif ev == "terminal" then
        break
    else
        error("unexpected wait event: " .. tostring(ev))
    end
end
local res = assert(watch:result())
assert(res.status == "done" and res.value == 2)
assert(cam_mock.stats().active_fds == 0)
assert(cam_mock.stats().mapped_buffers == 0)

-- Case 2: Reopen and verify forced thread.stop() unwinds held frames and frees driver buffers.
local cam2 = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
local orphan = assert(thread.start(script, { consumer = true, hold = true }, {
    inbox = { depth = 2, item_size = 8 },
    watch = true,
    timeout_ms = 0,
}))
local tx2, watch2 = assert(ipc.open(orphan.job_id)), orphan.watch
local f3 = assert(cam2:read(1000))
assert(f3:send(tx2))
assert(ipc.wait({watch2}, 3000)[watch2] == "progress")
assert(watch2:progress() == 1)

cam2:close()
assert(thread.stop(orphan.job_id))
assert(ipc.wait({watch2}, 3000)[watch2] == "terminal")
watch2:result()

local settled = false
for _ = 1, 50 do
    local st = cam_mock.stats()
    if st.active_fds == 0 and st.mapped_buffers == 0 then
        settled = true
        break
    end
    time.sleep_ms(10)
end
assert(settled, "driver resources did not drain after thread.stop")

local cam3 = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
do
    local f <close> = assert(cam3:read(1000))
    assert(f:info().valid and f:info().bytes == 640 * 480 * 2)
end
cam3:close()
