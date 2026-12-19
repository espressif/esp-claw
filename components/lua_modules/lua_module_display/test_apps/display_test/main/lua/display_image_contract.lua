local display = require("display")
local image = require("image")
local options = type(args) == "table" and args or {}
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local frame <close> = image.load_file(options.image_path or "/system/apps/flappybird/assets/icon.jpg")
local frame_info = frame:info()
local checks = 0

local function rejects(fn, ...)
    assert(not pcall(fn, ...), "expected an error")
    checks = checks + 1
end

local function dirty()
    screen:endFrame()
    return screen:stats().dirtyPixels
end

local layer <close> = display.OffscreenCanvas(16, 8)
local layer_ctx = layer:getContext("2d")
layer_ctx.fillStyle = "#00ff00"
layer_ctx:fillRect(0, 0, 16, 8)

screen:beginFrame({ clear = "#000000" })
assert(screen:endFrame())
-- Without smoothing, axis-aligned draws keep the natural, stretched and source-rectangle forms pixel
-- exact; destination edges snap in device space, so fractional sizes survive scaling.
ctx.imageSmoothingEnabled = false
screen:beginFrame()
ctx:drawImage(layer, 0, 0)
assert(dirty() == 16 * 8, "natural size")
screen:beginFrame()
ctx:drawImage(layer, 0, 0, 8, 4)
assert(dirty() == 8 * 4, "scaled size")
screen:beginFrame()
ctx:drawImage(layer, 0, 0, 4, 4, 2, 2, 8, 8)
assert(dirty() == 8 * 8, "source rectangle")
screen:beginFrame()
ctx:drawImage(layer, 4, 4, -4, -4)
assert(dirty() == 4 * 4, "negative sizes extend left and up")
screen:beginFrame()
ctx:scale(4)
ctx:drawImage(layer, 0, 0, 0.5, 0.5)
assert(dirty() == 2 * 2, "fractional size under scale")

-- With smoothing, resized images are filtered through the affine path; unscaled copies stay exact.
ctx.imageSmoothingEnabled = true
screen:beginFrame()
ctx:drawImage(layer, 0.4, 0)
assert(dirty() == 16 * 8, "unscaled copy with smoothing")
screen:beginFrame({ clear = "#000000" })
ctx:drawImage(layer, 0, 0, 8, 4)
assert(screen:endFrame(), "smoothed scaled draw drew nothing")

-- Rotation, flips and globalAlpha go through the affine image path.
for _, smooth in ipairs({ true, false }) do
    screen:beginFrame()
    ctx.imageSmoothingEnabled = smooth
    ctx.globalAlpha = 0.75
    ctx:save()
    ctx:translate(12, 12)
    ctx:rotate(math.pi / 6)
    ctx:scale(-1.5, 0.5)
    ctx:drawImage(layer, -8, -4)
    ctx:restore()
    ctx.globalAlpha = 1
    assert(screen:endFrame(), "transformed draw drew nothing")
end
ctx.imageSmoothingEnabled = true

local sw, sh = math.min(24, frame_info.width), math.min(16, frame_info.height)
screen:beginFrame()
ctx:drawImage(frame, 0, 0)
assert(screen:endFrame(), "natural-size image frame drew nothing")
screen:beginFrame()
ctx:drawImage(frame, 0, 0, sw, sh, 0.4, 0.6, 48.4, 48)
assert(screen:endFrame(), "image frame source rectangle drew nothing")
screen:beginFrame()
ctx:scale(0.5)
ctx:drawImage(frame, 0, 0)
assert(screen:endFrame(), "scaled image frame drew nothing")

screen:beginFrame()
ctx.globalAlpha = 0
ctx:drawImage(frame, 0, 0)
ctx:blit(0, 0, "\0\248", { width = 1, height = 1, format = "rgb565" })
ctx.globalAlpha = 1
ctx:drawImage(layer, 0, 0, 0, 4)
ctx:drawImage(layer, 0, 0, 0, 8, 0, 0, 8, 8)
assert(not screen:endFrame(), "invisible draws submitted pixels")

screen:beginFrame()
rejects(ctx.drawImage, ctx, frame, 0)
rejects(ctx.drawImage, ctx, frame, 0, 0, 1, 1, 1, 1)
rejects(ctx.drawImage, ctx, frame, 0.5, 0, 4, 4, 0, 0, 4, 4)
rejects(ctx.drawImage, ctx, frame, frame_info.width, 0, 1, 1, 0, 0, 4, 4)
rejects(ctx.drawImage, ctx, {}, 0, 0)
rejects(layer_ctx.drawImage, layer_ctx, layer, 0, 0)
rejects(ctx.blit, ctx, 0, 0, "\0", { width = 1, height = 1, format = "rgb565" })
rejects(ctx.blit, ctx, 0, 0, "\0\0\0", { width = 1, height = 1, format = "rgb565" })
rejects(ctx.blit, ctx, 0, 0, "", { width = 0x7FFFFFFF, height = 0x7FFFFFFF, format = "rgb888" })
ctx:blit(0, 0, "\0\248", { width = 1, height = 1, format = "rgb565" })
ctx:blit(1, 0, "\255\0\0", { width = 1, height = 1, format = "rgb888" })
ctx:blit(2, 0, "\0\0\255", { width = 1, height = 1, format = "bgr888" })
assert(screen:endFrame())
frame:release()
layer:close()
screen:beginFrame()
rejects(ctx.drawImage, ctx, frame, 0, 0)
rejects(ctx.drawImage, ctx, layer, 0, 0)
assert(not screen:endFrame(), "failed image draw dirtied frame")
print(string.format("[display_image_contract] PASS checks=%d; first three pixels should all be red", checks))
