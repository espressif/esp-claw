local display = require("display")
local image = require("image")
local lvgl = require("lvgl")
local time = require("time")
local board_manager = require("board_manager")
local system = require("system")
local imu = require("imu")
local i2c = require("i2c")
local button = require("button")
local mcpwm = require("mcpwm")
local led_strip = require("led_strip")
local environmental_sensor = require("environmental_sensor")
local motion_detect = require("motion_detect")
local event_publisher = require("event_publisher")
local http_server = require("http_server")

local function rejects(fn, pattern)
    local ok, err = pcall(fn)
    assert(not ok, "expected error matching: " .. pattern)
    assert(tostring(err):find(pattern, 1, true), "unexpected error: " .. tostring(err))
end

local function read_prefix(path, n)
    local f = assert(io.open(path, "rb"))
    local head = assert(f:read(n))
    f:close()
    return head
end

local function remove_if_exists(path)
    pcall(os.remove, path)
end

local PNG_PATH = "/storage/sim_disp_shot.png"
local JPG_PATH = "/storage/sim_disp_shot.jpg"
local LVGL_PATH = "/storage/sim_lvgl_shot.png"
remove_if_exists(PNG_PATH)
remove_if_exists(JPG_PATH)
remove_if_exists(LVGL_PATH)

-- 1. Display screenshot -> image transforms -> save_file (PNG & JPEG) -> PNG load_file -> drawImage(frame).
do
    local screen <close> = assert(display.open())
    local ctx = screen:getContext("2d")
    assert(screen:beginFrame({ clear = "#102030" }) == 0)
    ctx.fillStyle = "#e03020"
    ctx:fillRect(8, 8, 64, 48)
    assert(screen:endFrame())

    local shot <close> = assert(screen:screenshot())
    local si = shot:info()
    assert(si.valid and si.width == screen.width and si.height == screen.height and si.pixel_format == "RGBP")

    local png_res = assert(image.save_file(PNG_PATH, shot))
    local jpg_res = assert(image.save_file(JPG_PATH, shot))
    assert(png_res.bytes > 0 and jpg_res.bytes > 0)
    assert(read_prefix(PNG_PATH, 4) == "\137PNG", "saved file is not a PNG")
    assert(read_prefix(JPG_PATH, 3) == "\255\216\255", "saved file is not a JPEG")

    local reloaded <close> = assert(image.load_file(PNG_PATH))
    local ri = reloaded:info()
    assert(ri.valid and ri.width == si.width and ri.height == si.height and ri.pixel_format == "RGB3")

    local xform <close> = image.transform(shot, {
        crop = { x = 8, y = 8, width = 48, height = 32 },
        width = 24,
        height = 16,
        rotate = 90,
        flip_x = true,
        filter = "bilinear",
    })
    local xi = xform:info()
    assert(xi.width == 24 and xi.height == 16 and xi.pixel_format == "RGBP")

    local cropped <close> = image.crop(shot, { x = 0, y = 0, width = 16, height = 16 })
    local rotated <close> = image.rotate(cropped, 90)
    local flipped <close> = image.flip(rotated, "horizontal")
    local resized <close> = image.transform(shot, { crop = { x = 0, y = 0, width = 32, height = 32 }, width = 16, height = 16 })
    local gray <close> = image.convert(resized, image.GRAY8)
    local bgr <close> = image.convert(resized, image.BGR888)
    assert(gray:info().pixel_format == "GREY" and bgr:info().pixel_format == "BGR3")
    assert(#flipped:data() == 16 * 16 * 2)

    assert(screen:beginFrame({ clear = "#000000" }))
    ctx:drawImage(flipped, 0, 0)
    assert(screen:endFrame())
end

-- 2. LVGL screenshot -> image.save_file -> image.load_file round-trip.
lvgl.init()
local lv_ok, lv_err = xpcall(function()
    local scr = lvgl.create_screen()
    scr:set_style({ bg_color = "#102030" })
    local lbl = lvgl.label(scr, { x = 8, y = 8, text = "SIM SHOT" })
    assert(lbl)
    scr:load()
    time.sleep_ms(30)

    local lv_shot <close> = assert(lvgl.screenshot())
    local li = lv_shot:info()
    assert(li.valid and li.width > 0 and li.height > 0 and li.pixel_format == "BGR3")
    local saved = assert(image.save_file(LVGL_PATH, lv_shot))
    assert(saved.bytes > 0 and read_prefix(LVGL_PATH, 4) == "\137PNG")

    local loaded <close> = assert(image.load_file(LVGL_PATH))
    assert(loaded:info().width == li.width and loaded:info().height == li.height)
end, debug.traceback)
lvgl.deinit()
assert(lv_ok, lv_err)

remove_if_exists(PNG_PATH)
remove_if_exists(JPG_PATH)
remove_if_exists(LVGL_PATH)

-- 3. Unsupported hardware capabilities must fail explicitly rather than silently succeeding.
rejects(function() mcpwm.new({}) end, "not supported")
rejects(function() led_strip.new({}) end, "not supported")
rejects(function() environmental_sensor.read() end, "not supported")
rejects(function() motion_detect.detect() end, "not supported")
rejects(function() motion_detect.reset() end, "not supported")
rejects(function() event_publisher.publish_trigger({}) end, "not supported")
rejects(function() http_server.app("demo") end, "not supported")

local bus = i2c.borrow(0)
rejects(function() bus:device(0x68) end, "not supported")
bus:close()

-- 4. Documented mocks and firmware-aligned query APIs.
do
    local gpio <close> = assert(button.open({type = "gpio", gpio = 4, active_level = 1}))
    assert(gpio:is_pressed() == false and button.get_key_level(gpio) == 0)
end
local btn = button.new(0, 0)
assert(button.get_key_level(btn) == 1)
assert(button.dispatch() == 0)
assert(button.close(btn))

local imu_dev = imu.new({ chip = "bmi270", bus = i2c.borrow(0) })
local sample = imu_dev:read()
assert(type(sample.accel.z) == "number" and type(sample.sens_time) == "number")
imu_dev:close()

local orient = assert(board_manager.get_orientation())
assert(orient.imu and orient.imu.frame == "display_rhs")
assert(board_manager.get_display_shape().shape == "rect")

local mem = system.memory()
assert(mem.internal and mem.internal.total == 4 * 1024 * 1024 and mem.internal.free > 0)

print("IMAGE_AND_MOCKS_CONTRACT_OK")
