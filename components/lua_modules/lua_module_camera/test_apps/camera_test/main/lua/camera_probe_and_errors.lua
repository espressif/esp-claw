local camera = require("camera")
local cam_mock = require("cam_mock")

local function assert_has_format(caps, target_fmt)
    for _, f in ipairs(caps.formats) do
        if f.format == target_fmt then
            return f
        end
    end
    error("missing expected format: " .. tostring(target_fmt))
end

local devs = camera.list_devices()
assert(#devs == 2, "expected 2 virtual devices, got " .. tostring(#devs))
assert(devs[1].path == "/dev/video2" and devs[1].source == "dvp" and devs[1].removable == false)
assert(devs[2].path == "/dev/video40" and devs[2].source == "usb_uvc" and devs[2].removable == true)

local caps0 = assert(camera.probe("/dev/video2"))
assert(#caps0.formats == 3)
local uyvy = assert_has_format(caps0, "UYVY")
assert(#uyvy.sizes == 2)
assert(uyvy.sizes[1].w == 640 and uyvy.sizes[1].h == 480 and #uyvy.sizes[1].fps == 2)
assert(uyvy.sizes[2].w == 1280 and uyvy.sizes[2].h == 720 and uyvy.sizes[2].fps[1] == 25)
assert_has_format(caps0, "RGBP")
local jpeg = assert_has_format(caps0, "JPEG")
assert(jpeg.compressed == true and #jpeg.sizes == 1 and jpeg.sizes[1].w == 640 and jpeg.sizes[1].h == 480)
assert(caps0.controls.hmirror ~= nil and caps0.controls.vflip ~= nil and caps0.controls.brightness ~= nil)

local caps1 = assert(camera.probe("/dev/video40"))
local yuyv = assert_has_format(caps1, "YUYV")
assert(yuyv.size_range ~= nil)
assert(yuyv.size_range.min_w == 160 and yuyv.size_range.max_w == 640 and yuyv.size_range.step_w == 16)
assert(yuyv.size_range.min_h == 120 and yuyv.size_range.max_h == 480 and yuyv.size_range.step_h == 8)
assert(caps1.controls.gain ~= nil and caps1.controls.gain.min == 0 and caps1.controls.gain.max == 100)

local missing, missing_err = camera.probe("/dev/video99")
assert(missing == nil and missing_err and missing_err.code == "not_found")

local no_dev, no_dev_err = camera.open("/dev/video99")
assert(no_dev == nil and no_dev_err and no_dev_err.code == "not_found")
assert(cam_mock.stats().active_fds == 0)

local bad_fmt, bad_fmt_err = camera.open("/dev/video2", { format = {"MJPG"}, settle = 0 })
assert(bad_fmt == nil and bad_fmt_err and (bad_fmt_err.code == "unsupported" or bad_fmt_err.code == "driver_error"))
assert(cam_mock.stats().active_fds == 0)

-- Joint format+size negotiation skips JPEG (640x480 only) and selects UYVY (1280x720).
local joint_cam = assert(camera.open("/dev/video2", {
    width = 1280, height = 720, format = {"JPEG", "UYVY"}, settle = 0,
}))
assert(joint_cam:info().format == "UYVY" and joint_cam:info().width == 1280 and joint_cam:info().height == 720)
joint_cam:close()

-- Omitting width/height keeps device default dimensions when compatible.
local def_cam = assert(camera.open("/dev/video2", { format = {"RGBP"}, settle = 0 }))
assert(def_cam:info().format == "RGBP" and def_cam:info().width == 1280 and def_cam:info().height == 720)
def_cam:close()

-- Reset back to 640x480 default and check rejected single-side dimensions + wrong control types.
cam_mock.reset()
assert(not pcall(camera.open, "/dev/video2", { width = 640 }))
assert(not pcall(camera.open, "/dev/video2", { height = 480 }))

-- Argument programming errors raise Lua errors and must not leak handles or leases.
assert(not pcall(camera.open, "/dev/video2", { unknown_opt = true }))
assert(not pcall(camera.open, "/dev/video2", { format = {"BAD"} }))
assert(not pcall(camera.open, "/dev/video2", { buffers = 0 }))
assert(not pcall(camera.open, "/dev/video2", { policy = "invalid" }))

local cam = assert(camera.open("/dev/video2", { settle = 0 }))
local bad_t1, bad_t1_err = cam:set_control("brightness", true)
assert(bad_t1 == nil and bad_t1_err and bad_t1_err.code == "unsupported")
local bad_t2, bad_t2_err = cam:set_control("hmirror", 1)
assert(bad_t2 == nil and bad_t2_err and bad_t2_err.code == "unsupported")
local busy_probe, busy_err = camera.probe("/dev/video2")
assert(busy_probe == nil and busy_err and busy_err.code == "busy")

-- Probing another inactive device still succeeds while /dev/video2 is open.
local idle_probe = assert(camera.probe("/dev/video40"))
assert(#idle_probe.formats >= 1)

cam:close()
assert(not pcall(cam.read, cam, 100))
assert(not pcall(cam.info, cam))
assert(not pcall(cam.set_control, cam, "hmirror", true))
assert(cam_mock.stats().active_fds == 0)
assert(cam_mock.stats().mapped_buffers == 0)
