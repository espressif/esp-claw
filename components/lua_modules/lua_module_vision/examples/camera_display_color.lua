local camera = require("camera")
local color_detect = require("color_detect")
local time = require("time")
local display = require("display")
local image = require("image")
local screen, screen_info, ctx

local TAG = "[camera_display_color]"
local RUN_SECONDS = 30
local CAPTURE_TIMEOUT_MS = 3000
local FRAME_PERIOD_MS = 30
local FRAME_OPTS = { clear = 0xFF000000 }
-- Whatever the sensor exposes; image.convert covers any of these on output.
local CAMERA_OPEN_OPTS = { format = { "JPEG", "RGBP", "YUYV", "UYVY", "YU12" }, width = 320, height = 240, nearest = true, }
local COLOR_OPTS = {
    -- LAB envelope converted from HSV green {35,100,100}..{85,255,255}.
    l_min = 35,
    l_max = 97,
    a_min = -88,
    a_max = -12,
    b_min = -3,
    b_max = 92,
    x_stride = 2,
    y_stride = 2,
    min_pixels = 250,
    max_blob_pixels = 20000,
}

local display_started = false
local camera_started = false

local function contain(src_w, src_h, w, h)
    local dw, dh = w, h
    if w * src_h <= h * src_w then
        dh = math.max(1, w * src_h // src_w)
    else
        dw = math.max(1, h * src_w // src_h)
    end
    return (w - dw) // 2, (h - dh) // 2, dw, dh
end

local function stroke_box(x, y, w, h, color)
    if w == 1 or h == 1 then
        ctx.fillStyle = color
        ctx:fillRect(x, y, w, h)
    else
        ctx.strokeStyle = color
        ctx:strokeRect(x + 0.5, y + 0.5, w - 1, h - 1)
    end
end

local function clamp(value, min_value, max_value)
    if value < min_value then
        return min_value
    end
    if value > max_value then
        return max_value
    end
    return value
end

local function map_x(value, image_w, dx, dw)
    return clamp(dx + math.floor(value * dw / image_w), 0, screen_info.width - 1)
end

local function map_y(value, image_h, dy, dh)
    return clamp(dy + math.floor(value * dh / image_h), 0, screen_info.height - 1)
end

local function draw_source_roi(detect_result, image_w, image_h, dx, dy, dw, dh)
    local source_w = detect_result.source_width or image_w
    local source_h = detect_result.source_height or image_h
    if source_w <= 0 or source_h <= 0 or source_w >= image_w and source_h >= image_h then
        return
    end

    local x = map_x(detect_result.source_x or 0, image_w, dx, dw)
    local y = map_y(detect_result.source_y or 0, image_h, dy, dh)
    local w = math.max(1, math.floor(source_w * dw / image_w))
    local h = math.max(1, math.floor(source_h * dh / image_h))
    stroke_box(x, y, clamp(w, 1, screen_info.width - x), clamp(h, 1, screen_info.height - y), 0xFF40A0FF)
end

local function draw_center_cross(cx, cy)
    local x = clamp(math.floor(cx + 0.5), 0, screen_info.width - 1)
    local y = clamp(math.floor(cy + 0.5), 0, screen_info.height - 1)
    local x0 = clamp(x - 6, 0, screen_info.width - 1)
    local y0 = clamp(y - 6, 0, screen_info.height - 1)
    ctx.fillStyle = 0xFFFFFFFF
    ctx:fillRect(x0, y, math.min(13, screen_info.width - x0), 1)
    ctx:fillRect(x, y0, 1, math.min(13, screen_info.height - y0))
end

local function draw_color_box(detect_result, image_w, image_h, dx, dy, dw, dh)
    draw_source_roi(detect_result, image_w, image_h, dx, dy, dw, dh)

    if detect_result.detected ~= true then
        return
    end

    -- Use the preview rectangle so the overlay box follows the preview pixels.
    local x1 = map_x(detect_result.left or detect_result.x or 0, image_w, dx, dw)
    local y1 = map_y(detect_result.top or detect_result.y or 0, image_h, dy, dh)
    local right = detect_result.right or ((detect_result.x or 0) + (detect_result.box_width or 1) - 1)
    local bottom = detect_result.bottom or ((detect_result.y or 0) + (detect_result.box_height or 1) - 1)
    local x2 = clamp(dx + math.floor((right + 1) * dw / image_w) - 1, 0, screen_info.width - 1)
    local y2 = clamp(dy + math.floor((bottom + 1) * dh / image_h) - 1, 0, screen_info.height - 1)
    local w = x2 - x1 + 1
    local h = y2 - y1 + 1

    if w <= 0 or h <= 0 then
        return
    end
    stroke_box(x1, y1, w, h, 0xFF50FF50)
    if w > 4 and h > 4 then
        stroke_box(x1 + 1, y1 + 1, w - 2, h - 2, 0xFFFFFF40)
    end

    local cx = detect_result.cx and map_x(detect_result.cx, image_w, dx, dw) or (x1 + w * 0.5)
    local cy = detect_result.cy and map_y(detect_result.cy, image_h, dy, dh) or (y1 + h * 0.5)
    draw_center_cross(cx, cy)
end

local function cleanup()
    if display_started then
        pcall(screen.close, screen)
        display_started = false
    end
    if camera_started then
        pcall(camera.close)
        camera_started = false
    end
    pcall(color_detect.release)
end

local function draw_result_overlay(frame_index, remaining_s, detect_result)
    local detected = detect_result.detected == true
    local pixels = detect_result.pixels or 0
    local score = detect_result.score or 0
    local status = detected and "FOUND" or "SEARCH"

    -- Draw an ASCII status bar after the camera preview so detection result is visible on screen.
    ctx.fillStyle = detected and 0xFF187030 or 0xFF181818
    ctx:fillRect(0, 0, screen_info.width, 48)
    ctx.fillStyle = 0xFFFFFFFF
    ctx.font = "16px sans-serif"
    ctx:fillText(string.format("color: %s", status), 8, 6)
    ctx.font = "12px sans-serif"
    ctx:fillText(string.format("score=%.3f px=%d frame=%d left=%ds", score, pixels, frame_index, remaining_s), 8, 28)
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

ok, err = pcall(camera.open, camera_path, CAMERA_OPEN_OPTS)
if not ok then
    print(TAG .. " SKIP: camera.open failed: " .. tostring(err))
    cleanup()
    return
end
camera_started = true
print(string.format("%s using format=%s", TAG, camera.info().pixel_format))

local run_ok, run_err = xpcall(function()
    ctx = screen:getContext("2d")
    ctx.textAlign = "left"
    ctx.textBaseline = "top"
    -- Per-frame previews take the fast nearest-pixel scaling path.
    ctx.imageSmoothingEnabled = false

    local stream = camera.info()
    local start_s = os.time()
    local deadline_s = start_s + RUN_SECONDS
    local frames = 0
    local detected_frames = 0
    local ticker = time.periodic(FRAME_PERIOD_MS)

    print(string.format("%s start %ds stream=%dx%d format=%s", TAG, RUN_SECONDS, stream.width, stream.height, tostring(stream.pixel_format)))

    while os.time() < deadline_s do
        local now_s = os.time()
        local remaining_s = deadline_s - now_s
        local frame <close> = camera.get_frame(CAPTURE_TIMEOUT_MS)
        local rgb565 <close> = image.convert(frame, image.RGB565)
        local rgb_info = rgb565:info()
        local detect_result = color_detect.detect(rgb565, COLOR_OPTS)

        frames = frames + 1
        if detect_result.detected == true then
            detected_frames = detected_frames + 1
        end

        local dx, dy, dw, dh = contain(rgb_info.width, rgb_info.height, screen_info.width, screen_info.height)
        screen:beginFrame(FRAME_OPTS)
        ctx:drawImage(rgb565, dx, dy, dw, dh)
        draw_color_box(detect_result, rgb_info.width, rgb_info.height, dx, dy, dw, dh)
        draw_result_overlay(frames, remaining_s, detect_result)
        screen:endFrame()

        if frames == 1 or frames % 15 == 0 then
            print(string.format("%s frame=%d detected=%s score=%.3f pixels=%d box=%s,%s,%s,%s detected_frames=%d",
                TAG, frames, tostring(detect_result.detected), detect_result.score or 0, detect_result.pixels or 0,
                tostring(detect_result.left), tostring(detect_result.top), tostring(detect_result.right), tostring(detect_result.bottom), detected_frames))
        end

        ticker:wait()
    end

    screen:beginFrame(FRAME_OPTS)
    ctx.font = "20px sans-serif"
    ctx.fillStyle = 0xFFFFFFFF
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx:fillTextBox(string.format("Color test done\nframes=%d detected=%d", frames, detected_frames),
        screen_info.width / 2, screen_info.height / 2)
    screen:endFrame()

    print(string.format("%s PASS frames=%d detected_frames=%d", TAG, frames, detected_frames))
end, tostring)

cleanup()

if not run_ok then
    error(run_err)
end
