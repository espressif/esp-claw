local camera = require("camera")
local time = require("time")
local display = require("display")
local image = require("image")
local qrcode = require("qrcode_detect")
local screen, screen_info, ctx

local TAG = "[camera_qrcode]"
local RUN_SECONDS = 30
local FRAME_PERIOD_MS = 100
local CAPTURE_TIMEOUT_MS = 3000
local FRAME_OPTS = { clear = 0xFF000000 }
local CAMERA_OPEN_OPTS = { format = { "JPEG", "RGBP", "YUYV", "UYVY", "YU12" }, width = 320, height = 240, nearest = true, }

local display_started = false
local camera_started = false

local function clamp(value, min_value, max_value)
    return math.max(min_value, math.min(value, max_value))
end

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

local function draw_codes(result, image_w, image_h, ox, oy, draw_w, draw_h)
    -- Use the preview rectangle so the overlay boxes follow the preview pixels.
    for i = 1, result.count do
        local code = result[i]
        local x1 = clamp(ox + math.floor(code.left * draw_w / image_w), 0, screen_info.width - 1)
        local y1 = clamp(oy + math.floor(code.top * draw_h / image_h), 0, screen_info.height - 1)
        local x2 = clamp(ox + math.floor((code.right + 1) * draw_w / image_w) - 1, 0, screen_info.width - 1)
        local y2 = clamp(oy + math.floor((code.bottom + 1) * draw_h / image_h) - 1, 0, screen_info.height - 1)
        local width = x2 - x1 + 1
        local height = y2 - y1 + 1
        if width > 0 and height > 0 then
            stroke_box(x1, y1, width, height, 0xFF50FF50)
            if width > 4 and height > 4 then
                stroke_box(x1 + 1, y1 + 1, width - 2, height - 2, 0xFFFFFF40)
            end
        end
    end
end

local function draw_status(frames, decoded, count)
    local found = count > 0
    ctx.fillStyle = found and 0xFF187030 or 0xFF181818
    ctx:fillRect(0, 0, screen_info.width, 48)
    ctx.fillStyle = 0xFFFFFFFF
    ctx.font = "16px sans-serif"
    ctx:fillText(found and "QR: FOUND" or "QR: SEARCH", 8, 6)
    ctx.font = "12px sans-serif"
    ctx:fillText(string.format("found=%d decoded=%d frame=%d", count, decoded, frames), 8, 28)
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

local devices = camera.list_devices()
if #devices == 0 then
    print(TAG .. " SKIP: no capture video device available")
    return
end

local ok, err
screen, err = display.open()
if not screen then
    print(TAG .. " SKIP: display.open failed: " .. err.message)
    return
end
screen_info = screen:info()
display_started = true

ok, err = pcall(camera.open, devices[1].path, CAMERA_OPEN_OPTS)
if not ok then
    print(TAG .. " SKIP: camera.open failed: " .. tostring(err))
    cleanup()
    return
end
camera_started = true

local run_ok, run_err = xpcall(function()
    ctx = screen:getContext("2d")
    ctx.textAlign = "left"
    ctx.textBaseline = "top"
    -- Per-frame previews take the fast nearest-pixel scaling path.
    ctx.imageSmoothingEnabled = false

    local stream = camera.info()
    local deadline_s = os.time() + RUN_SECONDS
    local frames = 0
    local decoded = 0
    local ticker = time.periodic(FRAME_PERIOD_MS)

    print(string.format("%s start stream=%dx%d format=%s", TAG, stream.width, stream.height, tostring(stream.pixel_format)))
    while os.time() < deadline_s do
        local frame <close> = camera.get_frame(CAPTURE_TIMEOUT_MS)
        local result = qrcode.detect(frame)
        local rgb565 <close> = image.convert(frame, image.RGB565)
        local frame_info = rgb565:info()
        frames = frames + 1
        decoded = decoded + result.count

        local dx, dy, dw, dh = contain(frame_info.width, frame_info.height, screen_info.width, screen_info.height)
        screen:beginFrame(FRAME_OPTS)
        ctx:drawImage(rgb565, dx, dy, dw, dh)
        draw_codes(result, frame_info.width, frame_info.height, dx, dy, dw, dh)
        draw_status(frames, decoded, result.count)
        screen:endFrame()

        for i = 1, result.count do
            local code = result[i]
            print(string.format("%s frame=%d payload=%q box=%d,%d,%d,%d", TAG, frames, code.payload,
                code.left, code.top, code.right, code.bottom))
        end
        if frames == 1 or frames % 10 == 0 then
            print(string.format("%s frame=%d found=%d total_decoded=%d", TAG, frames, result.count, decoded))
        end
        ticker:wait()
    end
    print(string.format("%s PASS frames=%d decoded=%d", TAG, frames, decoded))
end, tostring)

cleanup()
if not run_ok then
    error(run_err)
end
