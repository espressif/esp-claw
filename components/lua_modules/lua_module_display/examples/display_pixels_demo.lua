local display = require("display")
local time = require("time")
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local info = screen:info()
local width, height = math.min(96, info.width), math.min(64, info.height)
local rows = {}

-- Raw RGB565 strings contain native little-endian pixels.
for y = 0, height - 1 do
    local row = {}
    for x = 0, width - 1 do
        local r, g = x * 31 // math.max(1, width - 1), y * 63 // math.max(1, height - 1)
        local pixel = (r << 11) | (g << 5) | 16
        row[#row + 1] = string.pack("<I2", pixel)
    end
    rows[#rows + 1] = table.concat(row)
end
local pixels = table.concat(rows)
local blit_options = { width = width, height = height, format = "rgb565" }

screen:beginFrame({ clear = "#101820" })
assert(not pcall(ctx.blit, ctx, 0, 0, pixels:sub(1, 16), blit_options), "short buffer accepted")
ctx:blit(0, 0, pixels, blit_options)
ctx:save()
ctx:translate(width // 2, height // 2)
ctx:beginPath()
ctx:rect(0, 0, width // 2, height // 2)
ctx:clip()
ctx:blit(0, 0, pixels, blit_options)
ctx:restore()
assert(screen:endFrame())
screen:beginFrame()
assert(not screen:endFrame(), "empty frame submitted pixels")
time.sleep_ms(1200)
print("[display_pixels_demo] PASS")
