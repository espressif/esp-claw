local camera = require("camera")
local cam_mock = require("cam_mock")
local time = require("time")
local wait = require("wait")

local function frame_seq(frame)
    return cam_mock.frame_seq(frame)
end

-- Concurrent dual-camera streams + wait.any() + duplicate-open protection.
cam_mock.set_interval_ms("/dev/video2", 4)
cam_mock.set_interval_ms("/dev/video40", 6)

local cam0 = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 2, policy = "latest", settle = 0,
}))
local cam1 = assert(camera.open("/dev/video40", {
    width = 320, height = 240, format = {"YUYV"}, buffers = 2, policy = "fifo", settle = 0,
}))

local dup, dup_err = camera.open("/dev/video2", { settle = 0 })
assert(dup == nil and dup_err and dup_err.code == "busy")

assert(cam0:info().state == "streaming" and cam0:info().width == 640 and cam0:info().format == "UYVY")
assert(cam1:info().state == "streaming" and cam1:info().width == 320 and cam1:info().format == "YUYV")

local seen0, seen1 = false, false
for _ = 1, 20 do
    local ready = wait.any({ cam0, cam1 }, 2000)
    assert(type(ready) == "table" and (ready[cam0] or ready[cam1]))
    if ready[cam0] then
        local f <close> = assert(cam0:read(1000))
        assert(f:info().bytes == 640 * 480 * 2)
        seen0 = true
    end
    if ready[cam1] then
        local f <close> = assert(cam1:read(1000))
        assert(f:info().bytes == 320 * 240 * 2)
        seen1 = true
    end
    if seen0 and seen1 then
        break
    end
end
assert(seen0 and seen1, "both cameras must deliver frames through wait.any")

-- Latest policy drops older frames while advancing monotonic sequence numbers.
local seq_start
do
    local f <close> = assert(cam0:read(1000))
    seq_start = frame_seq(f)
end
time.sleep_ms(80)
local seq_after
do
    local f <close> = assert(cam0:read(1000))
    seq_after = frame_seq(f)
end
assert(seq_after > seq_start + 1, "expected dropped frames under latest policy")
assert(cam0:stats().dropped > 0)

-- Controls on /dev/video2 including write-only vflip and bounds validation.
local ctrls = cam0:list_controls()
assert(ctrls.hmirror and ctrls.vflip and ctrls.brightness)
assert(cam0:set_control("hmirror", true))
assert(cam0:get_control("hmirror") == true)
assert(cam0:set_control("hmirror", false))
assert(cam0:get_control("hmirror") == false)
assert(cam0:set_control("brightness", 5))
assert(cam0:get_control("brightness") == 5)
local bad_b, bad_b_err = cam0:set_control("brightness", 99)
assert(not bad_b and bad_b_err ~= nil)
assert(cam0:set_control("vflip", true))
local vf, vf_err = cam0:get_control("vflip")
assert(vf == nil and vf_err and vf_err.code == "unsupported")

cam0:close()
cam1:close()

-- FIFO policy preserves contiguous frame sequences with zero drops.
local fifo_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, buffers = 4, policy = "fifo", settle = 0,
}))
local prev_seq = nil
for _ = 1, 6 do
    local f <close> = assert(fifo_cam:read(1000))
    local s = frame_seq(f)
    if prev_seq ~= nil then
        assert(s == prev_seq + 1, string.format("fifo skipped frame: prev=%d cur=%d", prev_seq, s))
    end
    prev_seq = s
end
assert(fifo_cam:stats().dropped == 0)
fifo_cam:close()

-- Settle discards initial frames deterministically.
cam_mock.reset()
cam_mock.set_interval_ms("/dev/video2", 2)
local s0_cam = assert(camera.open("/dev/video2", { buffers = 2, policy = "fifo", settle = 0 }))
local first_no_settle
do
    local f <close> = assert(s0_cam:read(1000))
    first_no_settle = frame_seq(f)
end
s0_cam:close()

cam_mock.reset()
cam_mock.set_interval_ms("/dev/video2", 2)
local s3_cam = assert(camera.open("/dev/video2", { buffers = 2, policy = "fifo", settle = 3 }))
local first_settled
do
    local f <close> = assert(s3_cam:read(1000))
    first_settled = frame_seq(f)
end
assert(first_settled == first_no_settle + 3,
    string.format("expected settle=3 to skip 3 frames (%d vs %d)", first_settled, first_no_settle))

-- try_read(), read(0) timeout accounting.
cam_mock.set_interval_ms("/dev/video2", 250)
while true do
    local f = s3_cam:try_read()
    if not f then
        break
    end
    f:release()
end
local tf, terr = s3_cam:try_read()
assert(tf == nil and terr == nil)
local rf, rerr = s3_cam:read(0)
assert(rf == nil and rerr and rerr.code == "timeout")
assert(s3_cam:stats().timeouts >= 1)
s3_cam:close()

-- start=false opens in configured state; policy/settle reconfigure skips buffer reallocation and keeps fps.
cam_mock.reset()
cam_mock.set_interval_ms("/dev/video2", 2)
local defer_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"UYVY"}, fps = 15, buffers = 2, policy = "latest", settle = 0, start = false,
}))
assert(defer_cam:info().state == "configured")
local alloc_before = cam_mock.stats().alloc_count
assert(defer_cam:start())
assert(defer_cam:info().state == "streaming")
do
    local f <close> = assert(defer_cam:read(1000))
    assert(f:info().valid)
end
assert(defer_cam:reconfigure({ policy = "fifo", settle = 0 }))
assert(cam_mock.stats().alloc_count == alloc_before, "lightweight reconfigure must not reallocate buffers")
assert(defer_cam:info().policy == "fifo" and defer_cam:info().fps == 15)
do
    local f <close> = assert(defer_cam:read(1000))
    assert(f:info().valid)
end
defer_cam:close()

-- JPEG variable-length frames are accepted within sizeimage estimate.
local jpeg_cam = assert(camera.open("/dev/video2", {
    width = 640, height = 480, format = {"JPEG"}, buffers = 1, policy = "fifo", settle = 0,
}))
do
    local jf <close> = assert(jpeg_cam:read(1000))
    local ji = jf:info()
    assert(ji.valid and ji.pixel_format == "JPEG" and ji.bytes >= 12000 and ji.bytes < 102400)
end
jpeg_cam:close()
