local camera = require("camera")
local cam_mock = require("cam_mock")
local image = require("image")
local thread = require("thread")
local time = require("time")
local ipc = thread.ipc

local opts = args or {}

if opts.consumer then
    local released = 0
    while true do
        local ready = assert(ipc.wait({"inbox", "cancel"}))
        if ready.inbox then
            local frame <close> = assert(image.receive_frame())
            assert(frame:info().valid)
            frame:release()
            released = released + 1
            assert(ipc.report_progress(released))
        elseif ready.cancel then
            return released
        end
    end
end

local script = assert(opts.script, "missing script path")
cam_mock.set_interval_ms("/dev/video2", 0)

local function measure_read_fps(policy, count)
    local cam = assert(camera.open("/dev/video2", {
        width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = policy, settle = 0,
    }))
    local prev_seq = nil
    local t0 = time.millis()
    for _ = 1, count do
        local f <close> = assert(cam:read(2000))
        local seq = cam_mock.frame_seq(f)
        if policy == "fifo" and prev_seq ~= nil then
            assert(seq == prev_seq + 1, "fifo dropped or reordered frame")
        end
        prev_seq = seq
    end
    local elapsed_ms = math.max(1, time.millis() - t0)
    local st = cam:stats()
    assert(st.errors == 0)
    if policy == "fifo" then
        assert(st.dropped == 0)
    end
    cam:close()
    return count * 1000.0 / elapsed_ms
end

local fifo_fps = measure_read_fps("fifo", 200)
local latest_fps = measure_read_fps("latest", 200)

-- Periodic sensor mode verifies immediate QBUF keeps buffers=2 free of driver backup_buffer drops.
cam_mock.set_sensor_mode("/dev/video2", true, 15)
local sensor_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
local s_t0 = time.millis()
for _ = 1, 30 do
    local f <close> = assert(sensor_cam:read(2000))
    assert(f:info().valid)
end
local sensor_ms = math.max(1, time.millis() - s_t0)
local sensor_st = sensor_cam:stats()
assert(sensor_st.errors == 0 and sensor_st.dropped == 0)
sensor_cam:close()
cam_mock.set_sensor_mode("/dev/video2", false, 0)
assert(cam_mock.stats().backup_drops == 0,
    "buffers=2 immediate QBUF should not starve periodic sensor: drops=" .. tostring(cam_mock.stats().backup_drops))

local cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
local child = assert(thread.start(script, { consumer = true }, {
    inbox = { depth = 2, item_size = 8 },
    watch = true,
    timeout_ms = 0,
}))
local tx, watch = assert(ipc.open(child.job_id)), child.watch
local ipc_frames = 100
local sent, released, peak = 0, 0, 0
local t0 = time.millis()
while released < ipc_frames do
    if sent < ipc_frames and (sent - released) < 2 then
        local f <close> = assert(cam:read(2000))
        peak = math.max(peak, cam:info().borrowed_frames)
        assert(f:send(tx))
        sent = sent + 1
    else
        assert(ipc.wait({watch}, 3000)[watch] == "progress")
        released = assert(watch:progress())
    end
end
local ipc_ms = math.max(1, time.millis() - t0)
local ipc_fps = ipc_frames * 1000.0 / ipc_ms

cam:close()
assert(ipc.request_cancel(child.job_id))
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
assert(res.status == "done" and res.value == ipc_frames)
assert(peak <= 2 and ipc_fps > 0)

local function round1(v)
    return math.floor(v * 10 + 0.5) / 10
end

return {
    fifo_fps = round1(fifo_fps),
    latest_fps = round1(latest_fps),
    sensor_b2_fps = round1(30 * 1000.0 / sensor_ms),
    ipc_fps = round1(ipc_fps),
    peak_borrowed = peak,
}
