--[[
  image_resize.lua

  Live LCD test for fused resize and conversion. Each camera frame is resized
  three ways and shown side-by-side so the operator can visually compare
  nearest vs bilinear, and confirm that GRAY8 resize works:

    left panel  : RGB565 nearest  scaled to fit panel
    right panel : RGB565 bilinear scaled to fit panel
    overlay     : per-frame timings for both filters and a small GRAY8 probe

  Hard-asserts the resized frame metadata (width/height/format/bytes) and that
  the resized frame outlives an explicit release of the source on a periodic
  spot check.
--]]

local camera = require("camera")
local time = require("time")
local display = require("display")
local image = require("image")
local screen, screen_info, ctx

local TAG = "[image_resize]"
local RUN_SECONDS = 20
local CAPTURE_TIMEOUT_MS = 3000
local FRAME_INTERVAL_MS = 40
local FRAME_OPTS = { clear = 0xFF000000 }
local CAMERA_OPEN_OPTS = { format = { "JPEG", "RGBP", "YUYV", "UYVY", "YU12" } }
local GRAY_PROBE_W = 64
local GRAY_PROBE_H = 64
local RELEASE_CHECK_EVERY_N = 10

local display_started = false
local cam

local function cleanup()
    if display_started then
        pcall(screen.close, screen)
        display_started = false
    end
    if cam then
        pcall(cam.close, cam)
        cam = nil
    end
end

local function assert_true(value, message)
    if not value then
        error(message, 2)
    end
end

local function assert_info(view, expected_w, expected_h, expected_format, expected_bytes, label)
    local info = view:info()
    assert_true(info.valid == true, label .. ": view should be valid")
    assert_true(info.width == expected_w and info.height == expected_h,
        string.format("%s: size %dx%d expected %dx%d", label, info.width, info.height, expected_w, expected_h))
    assert_true(info.pixel_format == expected_format,
        string.format("%s: format=%s expected=%s", label, tostring(info.pixel_format), expected_format))
    assert_true(info.bytes == expected_bytes,
        string.format("%s: bytes=%d expected=%d", label, info.bytes, expected_bytes))
end

local camera_devices = camera.list_devices()
if #camera_devices == 0 then
    print(TAG .. " SKIP: no capture video device available")
    return
end
local camera_path = camera_devices[1].path

local ok, err
screen, err = display.open()
if not screen then
    print(TAG .. " SKIP: display.open failed: " .. err.message)
    return
end
screen_info = screen:info()
display_started = true

local open_err
cam, open_err = camera.open(camera_path, CAMERA_OPEN_OPTS)
if not cam then
    print(TAG .. " SKIP: camera.open failed: " .. tostring(open_err and open_err.message))
    cleanup()
    return
end

local run_ok, run_err = xpcall(function()
    ctx = screen:getContext("2d")
    ctx.textAlign = "left"
    ctx.textBaseline = "top"

    local overlay_h = 60
    local panel_w = screen_info.width // 2
    local panel_h = math.max(32, screen_info.height - overlay_h - 16)
    local target_w = math.max(32, panel_w - 4)
    local target_h = math.max(32, panel_h - 4)
    local preview_y = overlay_h + 2
    local label_y = preview_y + target_h + 2

    print(string.format("%s start %ds panels=%dx%d target=%dx%d",
        TAG, RUN_SECONDS, panel_w, panel_h, target_w, target_h))

    local start_ms = time.millis()
    local run_ms = RUN_SECONDS * 1000
    local frames = 0
    local near_sum = 0
    local bilin_sum = 0
    local gray_sum = 0
    local release_checks = 0

    while time.elapsed_ms(start_ms) < run_ms do
        local remaining_s = math.max(0, (run_ms - time.elapsed_ms(start_ms)) // 1000)

        local frame <close>, read_err = cam:read(CAPTURE_TIMEOUT_MS)
        assert_true(frame ~= nil, "cam:read failed: " .. tostring(read_err and read_err.message))

        local t0 = time.millis()
        local near = image.transform(frame, { width = target_w, height = target_h, format = image.RGB565, filter = "nearest" })
        local t_near = time.millis() - t0
        assert_info(near, target_w, target_h, "RGBP", target_w * target_h * 2, "resize nearest")

        t0 = time.millis()
        local bilin = image.transform(frame, { width = target_w, height = target_h, format = image.RGB565, filter = "bilinear" })
        local t_bilin = time.millis() - t0
        assert_info(bilin, target_w, target_h, "RGBP", target_w * target_h * 2, "resize bilinear")

        t0 = time.millis()
        local gray = image.transform(frame, { width = GRAY_PROBE_W, height = GRAY_PROBE_H,
                                              format = image.GRAY8, filter = "bilinear" })
        local t_gray = time.millis() - t0
        assert_info(gray, GRAY_PROBE_W, GRAY_PROBE_H, "GREY", GRAY_PROBE_W * GRAY_PROBE_H, "resize gray")

        frames = frames + 1
        near_sum = near_sum + t_near
        bilin_sum = bilin_sum + t_bilin
        gray_sum = gray_sum + t_gray

        -- Independent-store invariant: release the source frame early and
        -- confirm the resized views remain drawable.
        if frames % RELEASE_CHECK_EVERY_N == 0 then
            frame:release()
            assert_true(near:info().valid == true, "nearest resized view should survive source release")
            assert_true(bilin:info().valid == true, "bilinear resized view should survive source release")
            assert_true(gray:info().valid == true, "gray resized view should survive source release")
            release_checks = release_checks + 1
        end

        screen:beginFrame(FRAME_OPTS)

        ctx:drawImage(near, 2, preview_y, target_w, target_h)
        ctx:drawImage(bilin, panel_w + 2, preview_y, target_w, target_h)

        ctx.fillStyle = 0xFF181818
        ctx:fillRect(0, 0, screen_info.width, overlay_h)
        ctx.fillStyle = 0xFFFFFFFF
        ctx.font = "14px sans-serif"
        ctx:fillText(string.format("image.resize  frame=%d  left=%ds", frames, remaining_s), 6, 4)
        ctx.font = "12px sans-serif"
        ctx:fillText(string.format("nearest=%dms  bilinear=%dms", t_near, t_bilin), 6, 22)
        ctx:fillText(string.format("gray%dx%d=%dms  release_checks=%d",
            GRAY_PROBE_W, GRAY_PROBE_H, t_gray, release_checks), 6, 38)

        if label_y + 14 <= screen_info.height then
            ctx.fillStyle = 0xFFFFFF00
            ctx.textAlign = "center"
            ctx.textBaseline = "middle"
            ctx:fillText("nearest", panel_w / 2, label_y + 7)
            ctx:fillText("bilinear", panel_w + panel_w / 2, label_y + 7)
            ctx.textAlign = "left"
            ctx.textBaseline = "top"
        end

        screen:endFrame()

        near:release()
        bilin:release()
        gray:release()

        if frames == 1 or frames % 10 == 0 then
            print(string.format("%s frame=%d near=%dms bilin=%dms gray=%dms",
                TAG, frames, t_near, t_bilin, t_gray))
        end

        if FRAME_INTERVAL_MS > 0 then
            time.sleep_ms(FRAME_INTERVAL_MS)
        end
    end

    assert_true(frames > 0, "no frames captured")

    local near_avg = near_sum / frames
    local bilin_avg = bilin_sum / frames
    local gray_avg = gray_sum / frames

    screen:beginFrame(FRAME_OPTS)
    ctx.font = "18px sans-serif"
    ctx.fillStyle = 0xFFFFFFFF
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx:fillTextBox(string.format("Resize PASS\nframes=%d\nnear=%.1fms\nbilin=%.1fms\ngray=%.1fms",
        frames, near_avg, bilin_avg, gray_avg), screen_info.width / 2, screen_info.height / 2)
    screen:endFrame()

    print(string.format("%s PASS frames=%d near_avg=%.1fms bilin_avg=%.1fms gray_avg=%.1fms release_checks=%d",
        TAG, frames, near_avg, bilin_avg, gray_avg, release_checks))
end, tostring)

cleanup()

if not run_ok then
    error(run_err)
end
