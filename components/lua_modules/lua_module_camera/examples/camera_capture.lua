-- Discover a camera, inspect its capabilities, apply optional sensor controls,
-- capture one frame, and save it to an image file.
--
-- Optional args (table):
--   path       (string)  V4L2 device path (defaults to the first listed camera)
--   width      (number)  requested width (default: 640)
--   height     (number)  requested height (default: 480)
--   format     (table)   preferred pixel formats (default: {"JPEG", "RGBP", "UYVY"})
--   hmirror    (boolean) horizontal mirror control if supported by the sensor
--   vflip      (boolean) vertical flip control if supported by the sensor
--   brightness (number)  brightness control if supported by the sensor
--   output     (string)  destination path (default: <storage_root>/camera_capture.jpg)
--   settle     (number)  warm-up frames discarded before read() (default: 3)
--   timeout_ms (number)  read timeout in milliseconds (default: 3000)

local camera = require("camera")
local image = require("image")
local storage = require("storage")

local opts = type(args) == "table" and args or {}

local function format_err(err)
    if type(err) == "table" then
        return string.format("%s (%s)", tostring(err.message or "unknown"), tostring(err.code or "error"))
    end
    return tostring(err)
end

local devices = camera.list_devices()
if #devices == 0 then
    error("no camera device available")
end

local path = opts.path or devices[1].path
local caps, probe_err = camera.probe(path)
if not caps then
    error("camera.probe failed for " .. tostring(path) .. ": " .. format_err(probe_err))
end

local cam <close>, open_err = camera.open(path, {
    width = opts.width or 640,
    height = opts.height or 480,
    format = opts.format or { "JPEG", "RGBP", "UYVY" },
    nearest = true,
    buffers = 1,
    settle = opts.settle ~= nil and opts.settle or 3,
})
if not cam then
    error("camera.open failed for " .. tostring(path) .. ": " .. format_err(open_err))
end

-- Apply requested sensor controls only when advertised by this device.
local supported = cam:list_controls()
for _, name in ipairs({ "hmirror", "vflip", "brightness" }) do
    if opts[name] ~= nil and supported[name] ~= nil then
        local ok, ctrl_err = cam:set_control(name, opts[name])
        if not ok then
            error("cam:set_control(" .. name .. ") failed: " .. format_err(ctrl_err))
        end
    end
end

local timeout_ms = opts.timeout_ms or 3000
local frame <close>, read_err = cam:read(timeout_ms)
if not frame then
    error("cam:read failed: " .. format_err(read_err))
end

local output = opts.output or storage.join_path(storage.get_root_dir(), "camera_capture.jpg")
local saved, save_err = image.save_file(output, frame)
if not saved then
    error("image.save_file failed for " .. tostring(output) .. ": " .. format_err(save_err))
end

local info = frame:info()
return {
    path = path,
    output = saved.path,
    width = saved.width,
    height = saved.height,
    format = info.pixel_format,
    bytes = saved.bytes,
    timestamp_us = info.timestamp_us,
}
