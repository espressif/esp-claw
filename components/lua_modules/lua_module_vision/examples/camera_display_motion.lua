local camera = require("camera")
local time = require("time")
local display = require("display")
local image = require("image")
local motion = require("motion_detect")
local screen, screen_info, ctx

local TAG = "[camera_display_motion]"
local RUN_SECONDS = 30
local CAPTURE_TIMEOUT_MS = 3000
local FRAME_PERIOD_MS = 30
local FRAME_OPTS = { clear = 0xFF000000 }
-- Whatever the sensor exposes; image.convert covers any of these on output.
local CAMERA_OPEN_OPTS = { format = { "JPEG", "RGBP", "YUYV", "UYVY", "YU12" }, width = 320, height = 240, nearest = true, }
local MOTION_OPTS = {
    pixel_diff_threshold = 24,
    active_pixel_percent = 5,
    confirm_frames = 2,
    hold_frames = 3,
}

local display_started = false
local camera_started = false
local detector = motion.new(MOTION_OPTS)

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

local function draw_motion_box(detect_result, image_w, image_h, ox, oy, draw_w, draw_h)
    local box = detect_result.box
    if not box or image_w <= 0 or image_h <= 0 then
        return
    end

    -- Use the preview rectangle so the overlay box follows the preview pixels.
    local x1 = clamp(ox + math.floor((box.left or box.x or 0) * draw_w / image_w), 0, screen_info.width - 1)
    local y1 = clamp(oy + math.floor((box.top or box.y or 0) * draw_h / image_h), 0, screen_info.height - 1)
    local x2 = clamp(ox + math.floor(((box.right or ((box.x or 0) + (box.width or 1) - 1)) + 1) * draw_w / image_w) - 1, 0, screen_info.width - 1)
    local y2 = clamp(oy + math.floor(((box.bottom or ((box.y or 0) + (box.height or 1) - 1)) + 1) * draw_h / image_h) - 1, 0, screen_info.height - 1)
    local w = x2 - x1 + 1
    local h = y2 - y1 + 1

    if w <= 0 or h <= 0 then
        return
    end
    stroke_box(x1, y1, w, h, 0xFFFFDC28)
    if w > 4 and h > 4 then
        stroke_box(x1 + 1, y1 + 1, w - 2, h - 2, 0xFFFF3030)
    end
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
end

local function draw_result_overlay(frame_index, remaining_s, detect_result)
    local ready = detect_result.ready == true
    local score = detect_result.score or 0
    local moved = detect_result.motion == true
    local status = moved and "MOTION" or (ready and "STILL" or "WARMUP")
    local bg = 0xFF181818

    if moved then
        bg = 0xFFA01818
    elseif ready then
        bg = 0xFF186030
    end

    -- Draw an ASCII status bar after the camera preview so detection result is visible on screen.
    ctx.fillStyle = bg
    ctx:fillRect(0, 0, screen_info.width, 48)
    ctx.fillStyle = 0xFFFFFFFF
    ctx.font = "16px sans-serif"
    ctx:fillText(string.format("motion: %s", status), 8, 6)
    ctx.font = "12px sans-serif"
    ctx:fillText(string.format("score=%.3f frame=%d left=%ds", score, frame_index, remaining_s), 8, 28)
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
    local moved_frames = 0
    local ticker = time.periodic(FRAME_PERIOD_MS)

    print(string.format("%s start %ds stream=%dx%d format=%s",
        TAG, RUN_SECONDS, stream.width, stream.height, tostring(stream.pixel_format)))

    while os.time() < deadline_s do
        local now_s = os.time()
        local remaining_s = deadline_s - now_s
        local frame <close> = camera.get_frame(CAPTURE_TIMEOUT_MS)
        local rgb565 <close> = image.convert(frame, image.RGB565)
        local rgb_info = rgb565:info()
        local detect_result = detector:detect(rgb565)

        frames = frames + 1
        if detect_result.motion == true then
            moved_frames = moved_frames + 1
        end

        local dx, dy, dw, dh = contain(rgb_info.width, rgb_info.height, screen_info.width, screen_info.height)
        screen:beginFrame(FRAME_OPTS)
        ctx:drawImage(rgb565, dx, dy, dw, dh)
        draw_motion_box(detect_result, rgb_info.width, rgb_info.height, dx, dy, dw, dh)
        draw_result_overlay(frames, remaining_s, detect_result)
        screen:endFrame()

        if frames == 1 or frames % 15 == 0 then
            print(string.format("%s frame=%d ready=%s motion=%s score=%.3f event=%s moved_frames=%d",
                TAG, frames, tostring(detect_result.ready), tostring(detect_result.motion),
                detect_result.score or 0, tostring(detect_result.event), moved_frames))
        end

        ticker:wait()
    end

    screen:beginFrame(FRAME_OPTS)
    ctx.font = "20px sans-serif"
    ctx.fillStyle = 0xFFFFFFFF
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx:fillTextBox(string.format("Motion test done\nframes=%d moved=%d", frames, moved_frames),
        screen_info.width / 2, screen_info.height / 2)
    screen:endFrame()

    print(string.format("%s PASS frames=%d moved_frames=%d", TAG, frames, moved_frames))
end, tostring)

cleanup()
detector:close()

if not run_ok then
    error(run_err)
end
