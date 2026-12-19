local camera = require("camera")
local cam_mock = require("cam_mock")
local wait = require("wait")

-- 1. 40-cycle soak test: open -> read -> stop -> start -> reconfigure -> read -> close.
cam_mock.set_interval_ms("/dev/video2", 1)
local configs = {
    { width = 640, height = 480, format = {"UYVY"} },
    { width = 640, height = 480, format = {"RGBP"} },
    { width = 1280, height = 720, format = {"UYVY"} },
}
for i = 1, 40 do
    local cfg1 = configs[(i - 1) % #configs + 1]
    local cfg2 = configs[i % #configs + 1]
    local cam = assert(camera.open("/dev/video2", {
        width = cfg1.width, height = cfg1.height, format = cfg1.format,
        buffers = 2, policy = "latest", settle = 0,
    }))
    do
        local f <close> = assert(cam:read(1000))
        assert(f:info().bytes == cfg1.width * cfg1.height * 2)
    end
    assert(cam:stop())
    assert(cam:info().state == "configured")
    assert(cam:start())
    assert(cam:info().state == "streaming")
    assert(cam:reconfigure({
        width = cfg2.width, height = cfg2.height, format = cfg2.format,
        buffers = 2, policy = "latest", settle = 0,
    }))
    do
        local f <close> = assert(cam:read(1000))
        assert(f:info().bytes == cfg2.width * cfg2.height * 2)
    end
    assert(cam:stats().errors == 0)
    cam:close()
    assert(cam_mock.stats().active_fds == 0)
end

-- 2. Reconfigure must refuse with busy while frames are borrowed, without breaking the stream.
local cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
local held = assert(cam:read(1000))
assert(cam:info().borrowed_frames == 1)
local ok, busy_err = cam:reconfigure({ width = 1280, height = 720, format = {"UYVY"} })
assert(not ok and busy_err and busy_err.code == "busy")
assert(cam:info().state == "streaming" and cam:info().width == 640)
held:release()
assert(cam:reconfigure({ width = 1280, height = 720, format = {"UYVY"} }))
assert(cam:info().width == 1280 and cam:info().height == 720)
do
    local f <close> = assert(cam:read(1000))
    assert(f:info().bytes == 1280 * 720 * 2)
end
cam:close()

-- 3. Fault injection: OOM during open releases lease and FD cleanly.
cam_mock.inject_oom("/dev/video2")
local oom_cam, oom_err = camera.open("/dev/video2", { buffers = 2, settle = 0 })
assert(oom_cam == nil and oom_err and oom_err.code == "no_mem")
assert(cam_mock.stats().active_fds == 0)
assert(cam_mock.stats().mapped_buffers == 0)

-- 4. Fault injection: corrupt / zero-byte frames are dropped safely without poisoning good frames.
cam_mock.inject_corrupt("/dev/video2", 4)
local corrupt_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
for _ = 1, 4 do
    local f <close> = assert(corrupt_cam:read(2000))
    assert(f:info().valid and f:info().bytes == 640 * 480 * 2)
end
corrupt_cam:close()

-- 5. Fault injection: disconnect after N frames wakes wait.any and surfaces disconnected error.
cam_mock.inject_disconnect_after("/dev/video2", 3)
local disc_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0,
}))
for _ = 1, 3 do
    local f <close> = assert(disc_cam:read(1000))
    assert(f:info().valid)
end
local saw_disc = false
for _ = 1, 4 do
    wait.any({ disc_cam }, 2000)
    local f, err = disc_cam:read(1000)
    if f then
        f:release()
    else
        assert(err and err.code == "disconnected", "expected disconnected, got " .. tostring(err and err.code))
        saw_disc = true
        break
    end
end
assert(saw_disc, "expected disconnected error after mock device unplug")
assert(disc_cam:info().state == "faulted")

-- 6. FAULTED -> reconfigure() recovers to configured -> start() resumes streaming.
cam_mock.inject_disconnect_after("/dev/video2", -1)
assert(disc_cam:reconfigure({ width = 640, height = 480, format = {"UYVY"}, buffers = 2, settle = 0 }))
assert(disc_cam:info().state == "configured")
assert(disc_cam:start())
assert(disc_cam:info().state == "streaming")
do
    local f <close> = assert(disc_cam:read(1000))
    assert(f:info().valid)
end
disc_cam:close()

-- 7. STREAMON OOM leaves queued buffers consistent so retrying cam:start() succeeds.
cam_mock.inject_streamon_oom("/dev/video2")
local retry_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "fifo", settle = 0, start = false,
}))
local sok, serr = retry_cam:start()
assert(not sok and serr and serr.code == "no_mem")
assert(retry_cam:info().state == "configured")
assert(retry_cam:start())
do
    local f <close> = assert(retry_cam:read(1000))
    assert(f:info().valid)
end
retry_cam:close()

-- 8. mmap returning NULL fails cleanly with no_mem and zero leaked resources.
cam_mock.inject_mmap_null("/dev/video2")
local null_cam, null_err = camera.open("/dev/video2", { buffers = 2, settle = 0 })
assert(null_cam == nil and null_err and null_err.code == "no_mem")
assert(cam_mock.stats().active_fds == 0 and cam_mock.stats().mapped_buffers == 0)

-- 9. Implicit cleanup via <close> and GC without explicit cam:close().
do
    local scoped <close> = assert(camera.open("/dev/video2", { buffers = 2, settle = 0 }))
    local f <close> = assert(scoped:read(1000))
    assert(f:info().valid)
end
assert(cam_mock.stats().active_fds == 0 and cam_mock.stats().mapped_buffers == 0)

local function open_and_drop()
    local c = assert(camera.open("/dev/video2", { buffers = 2, settle = 0 }))
    local f <close> = assert(c:read(1000))
    assert(f:info().valid)
end
open_and_drop()
collectgarbage("collect")
collectgarbage("collect")
assert(cam_mock.stats().active_fds == 0 and cam_mock.stats().mapped_buffers == 0)
