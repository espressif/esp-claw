local camera = require("camera")
local time = require("time")
local display = require("display")
local espdet = require("espdet")
local image = require("image")
local storage = require("storage")
local screen, screen_info, ctx

local TAG = "[espdet_face]"
local FRAME_OPTS = { clear = 0xFF000000 }
local a = type(args) == "table" and args or {}
local root = storage.get_root_dir()
local run_seconds = tonumber(a.run_seconds) or 30
local frame_period_ms = tonumber(a.frame_period_ms) or 100
local capture_timeout_ms = tonumber(a.capture_timeout_ms) or 3000
local score_threshold = tonumber(a.score_threshold) or 0.5
-- The model is loaded from writable DATA storage by default.
local model_path = type(a.model_path) == "string" and a.model_path or storage.join_path(root, "models", "espdet_pico_224_224_face.espdl")
local camera_open_opts = { format = { "RGBP", "YUYV", "UYVY", "JPEG" }, width = 320, height = 240, nearest = true }

local display_started = false
local camera_started = false
local model_loaded = false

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

local function draw_faces(result, image_w, image_h, ox, oy, draw_w, draw_h)
    -- Use the preview rectangle so the overlay boxes and keypoints follow the preview pixels.
    for i = 1, result.count do
        local face = result[i]
        local x1 = clamp(ox + math.floor(face.left * draw_w / image_w), 0, screen_info.width - 1)
        local y1 = clamp(oy + math.floor(face.top * draw_h / image_h), 0, screen_info.height - 1)
        local x2 = clamp(ox + math.floor((face.right + 1) * draw_w / image_w) - 1, 0, screen_info.width - 1)
        local y2 = clamp(oy + math.floor((face.bottom + 1) * draw_h / image_h) - 1, 0, screen_info.height - 1)
        local width = x2 - x1 + 1
        local height = y2 - y1 + 1
        if width > 0 and height > 0 then
            stroke_box(x1, y1, width, height, 0xFF50FF50)
            if width > 4 and height > 4 then
                stroke_box(x1 + 1, y1 + 1, width - 2, height - 2, 0xFFFFFF40)
            end
        end

        local points = face.keypoint
        if points and #points >= 2 then
            ctx.strokeStyle = 0xFFFF5050
            for point = 1, #points - 1, 2 do
                local x = clamp(ox + math.floor(points[point] * draw_w / image_w), 0, screen_info.width - 1)
                local y = clamp(oy + math.floor(points[point + 1] * draw_h / image_h), 0, screen_info.height - 1)
                ctx:strokeCircle(x, y, 1.5)
            end
        end
    end
end

local function draw_status(frames, faces)
    local found = faces > 0
    ctx.fillStyle = found and 0xFF187030 or 0xFF181818
    ctx:fillRect(0, 0, screen_info.width, 48)
    ctx.fillStyle = 0xFFFFFFFF
    ctx.font = "16px sans-serif"
    ctx:fillText(found and "FACE: FOUND" or "FACE: SEARCH", 8, 6)
    ctx.font = "12px sans-serif"
    ctx:fillText(string.format("faces=%d frame=%d", faces, frames), 8, 28)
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
    if model_loaded then
        pcall(espdet.unload)
        model_loaded = false
    end
end

assert(storage.exists(model_path), "face model not found: " .. model_path)

local devices = camera.list_devices()
if #devices == 0 then
    print(TAG .. " SKIP: no capture video device available")
    return
end
local device = type(a.device) == "string" and a.device or devices[1].path

local ok, err
screen, err = display.open()
if not screen then
    print(TAG .. " SKIP: display.open failed: " .. err.message)
    return
end
screen_info = screen:info()
display_started = true

ok, err = pcall(camera.open, device, camera_open_opts)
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

    espdet.load(model_path, { score_threshold = score_threshold })
    model_loaded = true

    local stream = camera.info()
    local deadline_s = os.time() + run_seconds
    local frames = 0
    local ticker = time.periodic(frame_period_ms)
    print(string.format("%s start stream=%dx%d format=%s", TAG, stream.width, stream.height, tostring(stream.pixel_format)))

    while os.time() < deadline_s do
        local frame <close> = camera.get_frame(capture_timeout_ms)
        local rgb565 <close> = image.convert(frame, image.RGB565)
        local frame_info = rgb565:info()
        local result = espdet.detect(rgb565, { score_threshold = score_threshold })
        frames = frames + 1

        local dx, dy, dw, dh = contain(frame_info.width, frame_info.height, screen_info.width, screen_info.height)
        screen:beginFrame(FRAME_OPTS)
        ctx:drawImage(rgb565, dx, dy, dw, dh)
        draw_faces(result, frame_info.width, frame_info.height, dx, dy, dw, dh)
        draw_status(frames, result.count)
        screen:endFrame()

        if frames == 1 or frames % 10 == 0 then
            print(string.format("%s frame=%d faces=%d", TAG, frames, result.count))
            for i = 1, result.count do
                local face = result[i]
                print(string.format("%s face[%d] score=%.3f box=%d,%d,%d,%d", TAG, i, face.score,
                    face.left, face.top, face.right, face.bottom))
            end
        end
        ticker:wait()
    end
    print(string.format("%s PASS frames=%d", TAG, frames))
end, tostring)

cleanup()
if not run_ok then
    error(run_err)
end
