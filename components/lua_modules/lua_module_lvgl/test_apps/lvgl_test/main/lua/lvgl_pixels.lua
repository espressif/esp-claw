-- picture:set_pixels copies display OffscreenCanvases and RGBP/BGR3 image frames into an LVGL image.
local lvgl = require("lvgl")
local display = require("display")
local image = require("image")

local W, H = 40, 30

local function rejects(fn, pattern)
    local ok, err = pcall(fn)
    assert(not ok, "expected an error")
    assert(tostring(err):find(pattern, 1, true), tostring(err))
end

local function sample(points)
    local frame <close> = assert(lvgl.screenshot())
    local width = frame:info().width
    local data = frame:data()
    local out = {}
    for i, p in ipairs(points) do
        local at = (p[2] * width + p[1]) * 3 + 1
        out[i] = { data:byte(at + 2), data:byte(at + 1), data:byte(at) }
    end
    return out
end

local function fill(canvas, color)
    local ctx = canvas:getContext("2d")
    ctx:clearRect(0, 0, canvas.width, canvas.height)
    ctx.fillStyle = color
    ctx:fillRect(0, 0, canvas.width, canvas.height)
end

local function near(rgb, r, g, b, label)
    local tolerance = 12
    assert(math.abs(rgb[1] - r) <= tolerance and math.abs(rgb[2] - g) <= tolerance and math.abs(rgb[3] - b) <= tolerance,
        string.format("%s: got %d,%d,%d want %d,%d,%d", label, rgb[1], rgb[2], rgb[3], r, g, b))
end

rejects(function() lvgl.init({bg_color = "#123"}) end, "bg_color")
lvgl.init({bg_color = "#092d38"})
local ok, err = xpcall(function()
    near(sample({ { 5, 5 } })[1], 9, 45, 56, "initial screen")
    local scr = lvgl.create_screen()
    scr:set_style({ bg_color = "#000000", pad = 0 })
    local picture = lvgl.image(scr, { x = 0, y = 0, w = W, h = H })
    scr:load()

    local blank = display.OffscreenCanvas(W, H, { format = "rgb565" })
    rejects(function() picture:set_pixels(blank, { w = 1 }) end, "call set_pixels(source) first")

    local surface = display.OffscreenCanvas(W, H, { format = "rgb565" })
    fill(surface, "#ff0000")
    assert(picture:set_pixels(surface))
    near(sample({ { 5, 5 } })[1], 255, 0, 0, "rgb565 upload")

    -- Only the rectangle is copied into the existing buffer.
    fill(surface, "#0000ff")
    assert(picture:set_pixels(surface, { x = 0, y = 0, w = W // 2, h = H }))
    local split = sample({ { 5, 5 }, { W - 5, 5 } })
    near(split[1], 0, 0, 255, "updated rect")
    near(split[2], 255, 0, 0, "outside rect")

    -- The widget keeps its copy after the source is gone.
    surface:close()
    collectgarbage("collect")
    near(sample({ { W - 5, 5 } })[1], 255, 0, 0, "after source release")
    rejects(function() picture:set_pixels(surface) end, "closed")

    local rgb = display.OffscreenCanvas(W, H, { format = "rgb888" })
    fill(rgb, "#00ff00")
    assert(picture:set_pixels(rgb))
    near(sample({ { 5, 5 } })[1], 0, 255, 0, "rgb888 upload")
    -- A rectangle only updates an image of the same size and format.
    rejects(function() picture:set_pixels(blank, { w = 1 }) end, "size and format")
    near(sample({ { 5, 5 } })[1], 0, 255, 0, "after rejected update")

    -- Premultiplied half-transparent red over black stays at half intensity.
    local argb = display.OffscreenCanvas(W, H, { format = "argb8888" })
    fill(argb, "rgba(255, 0, 0, 0.5)")
    assert(picture:set_pixels(argb))
    near(sample({ { 5, 5 } })[1], 128, 0, 0, "argb8888 premultiplied upload")

    -- Upload the cropped screenshot as RGBP; grayscale still requires conversion.
    local shot <close> = assert(lvgl.screenshot())
    local rect = { width = W, height = H }
    local tile <close> = image.transform(shot, { crop = rect, format = image.RGB565 })
    assert(tile:info().pixel_format == "RGBP")
    assert(picture:set_pixels(tile))
    near(sample({ { 5, 5 } })[1], 128, 0, 0, "RGBP frame upload")
    local gray <close> = image.transform(shot, { crop = rect, format = image.GRAY8 })
    rejects(function() picture:set_pixels(gray) end, "image.convert")

    rejects(function() picture:set_pixels("pixels") end, "image.frame or display OffscreenCanvas")
    rejects(function() picture:set_pixels(rgb, { x = W }) end, "rect.x")
    rejects(function() picture:set_pixels(rgb, { w = 0 }) end, "rect.w")
    rejects(function() picture:set_pixels(rgb, { width = 1 }) end, "unknown field width")
end, debug.traceback)
lvgl.deinit()
assert(ok, err)
print("lvgl set_pixels contract passed")
