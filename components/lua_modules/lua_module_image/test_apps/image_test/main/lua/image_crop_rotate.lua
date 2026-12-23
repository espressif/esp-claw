--[[
  image_crop_rotate.lua

  Device test for image.crop() and image.rotate().

  1. A camera frame is reduced to a small RGB565 base. Each crop and rotation is
     produced in RGB565 (PPA when the chip has one) and in GRAY8 (CPU). Both must match a
     Lua reference built from the gray base byte for byte, which also pins the
     clockwise direction of the PPA path.
  2. A YUV 4:2:2 camera frame is cropped directly and from a full-frame RGB565
     copy; the mean gray difference must stay small, which pins the crop offset.
  3. The full camera frame is cropped and rotated to report timings.
--]]

local camera = require("camera")
local image = require("image")
local time = require("time")

local TAG = "[image_crop_rotate]"
local BASE_W, BASE_H = 40, 30
local CAPTURE_TIMEOUT_MS = 3000
local MAX_YUV_GRAY_DIFF = 6

local function reference(gray, x, y, cw, ch, angle)
    local ow, oh = cw, ch
    if angle == 90 or angle == 270 then
        ow, oh = ch, cw
    end
    local out = {}
    for oy = 0, oh - 1 do
        for ox = 0, ow - 1 do
            local sx, sy
            if angle == 0 then
                sx, sy = ox, oy
            elseif angle == 90 then
                sx, sy = oy, ch - 1 - ox
            elseif angle == 180 then
                sx, sy = cw - 1 - ox, ch - 1 - oy
            else
                sx, sy = cw - 1 - oy, ox
            end
            local i = (y + sy) * BASE_W + x + sx + 1
            out[#out + 1] = gray:sub(i, i)
        end
    end
    return table.concat(out), ow, oh
end

local function gray_of(frame)
    local gray <close> = image.convert(frame, image.GRAY8)
    return gray:data()
end

local function check(frame, want, w, h, fourcc, label)
    local info = frame:info()
    assert(info.width == w and info.height == h and info.pixel_format == fourcc,
        string.format("%s: got %dx%d %s, expected %dx%d %s", label, info.width, info.height, info.pixel_format, w, h, fourcc))
    local got = fourcc == "GREY" and frame:data() or gray_of(frame)
    assert(got == want, label .. ": pixels differ from the reference")
end

local function timed(fn, ...)
    local t0 = time.millis()
    local result = fn(...)
    return result, time.millis() - t0
end

local devices = camera.list_devices()
if #devices == 0 then
    print(TAG .. " SKIP: no capture video device available")
    return
end
-- Optional args = { width, height } pick the capture size; 0 keeps the camera default.
local size = type(args) == "table" and args or {}
local cam, open_err = camera.open(devices[1].path, { width = size.width or 0, height = size.height or 0, format = { "YUYV", "UYVY", "RGBP", "JPEG" }, settle = 0 })
if not cam then
    print(TAG .. " SKIP: camera.open failed: " .. tostring(open_err and open_err.message))
    return
end

local run_ok, result = xpcall(function()
    local frame <close> = assert(cam:read(CAPTURE_TIMEOUT_MS))
    local info = frame:info()
    print(string.format("%s source %dx%d %s", TAG, info.width, info.height, info.pixel_format))

    local base <close> = image.transform(frame, { width = BASE_W, height = BASE_H, format = image.RGB565 })
    local gray = gray_of(base)
    local cases = 0
    for _, rect in ipairs({ { 0, 0, BASE_W, BASE_H }, { 3, 5, 17, 11 }, { 39, 29, 1, 1 }, { 1, 0, 38, BASE_H } }) do
        local x, y, cw, ch = rect[1], rect[2], rect[3], rect[4]
        local spec = { x = x, y = y, width = cw, height = ch }
        local label = string.format("crop %d,%d %dx%d", x, y, cw, ch)
        local rgb <close> = image.crop(base, spec)
        local mono <close> = image.transform(base, { crop = spec, format = image.GRAY8 })
        local want, ow, oh = reference(gray, x, y, cw, ch, 0)
        check(rgb, want, ow, oh, "RGBP", label .. " RGB565")
        check(mono, want, ow, oh, "GREY", label .. " GRAY8")
        for _, angle in ipairs({ 90, 180, 270, -90 }) do
            local turned <close> = image.rotate(rgb, angle)
            local turned_mono <close> = image.transform(rgb, { rotate = angle, format = image.GRAY8 })
            want, ow, oh = reference(gray, x, y, cw, ch, angle % 360)
            check(turned, want, ow, oh, "RGBP", label .. " rotate " .. angle .. " RGB565")
            check(turned_mono, want, ow, oh, "GREY", label .. " rotate " .. angle .. " GRAY8")
            cases = cases + 2
        end
    end

    local yuv_diff
    if info.pixel_format == "YUYV" or info.pixel_format == "UYVY" then
        local spec = { x = (info.width // 4) & ~1, y = info.height // 4, width = 32, height = 24 }
        local direct <close> = image.transform(frame, { crop = spec, format = image.RGB565 })
        local copy <close> = image.convert(frame, image.RGB565)
        local via_cpu <close> = image.crop(copy, spec)
        local a, b = gray_of(direct), gray_of(via_cpu)
        local sum = 0
        for i = 1, #a do
            sum = sum + math.abs(a:byte(i) - b:byte(i))
        end
        yuv_diff = sum / #a
        assert(yuv_diff <= MAX_YUV_GRAY_DIFF, string.format("YUV crop differs from CPU conversion: mean %.2f", yuv_diff))
        spec.x = spec.x + 1
        local odd <close> = image.transform(frame, { crop = spec, format = image.RGB565 })
        assert(odd:info().width == 32 and odd:info().pixel_format == "RGBP", "odd YUV crop falls back to CPU")
    end

    local side = math.min(info.width, info.height)
    -- Release each full-frame result at once so boards with 16 MB PSRAM keep enough contiguous memory.
    local square, t_crop = timed(image.crop, frame, { x = (info.width - side) // 2 & ~1, y = (info.height - side) // 2, width = side, height = side })
    assert(square:info().width == side and square:info().height == side, "full crop size")
    square:release()
    local turned, t_rotate = timed(image.rotate, frame, 90)
    assert(turned:info().width == info.height and turned:info().height == info.width, "full rotate size")
    turned:release()
    local mono, t_mono = timed(image.transform, frame, { rotate = 90, format = image.GRAY8 })
    assert(mono:info().width == info.height and mono:info().pixel_format == "GREY", "full gray rotate")
    mono:release()

    local summary = string.format("%s PASS cases=%d yuv_diff=%s crop%d=%dms rotate=%dms rotate_gray=%dms", TAG, cases,
        yuv_diff and string.format("%.2f", yuv_diff) or "n/a", side, t_crop, t_rotate, t_mono)
    print(summary)
    return summary
end, debug.traceback)

pcall(cam.close, cam)
if not run_ok then
    error(result, 0)
end
return result
