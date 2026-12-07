local time = require("time")
local display = require("display")

local TAG = "[display_text_style_demo]"
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local info = screen:info()
local width, height = info.width, info.height

local function text(value, x, y, style)
    ctx.font = (style.size or 16) .. "px sans-serif"
    ctx.fillStyle = style.color
    ctx.textAlign = style.align or "left"
    ctx.textBaseline = style.baseline or "top"
    if style.box then
        ctx:fillTextBox(value, x, y, style.box)
    else
        ctx:fillText(value, x, y)
    end
end

local function metric(y, name, value, color)
    text(name, 18, y, { color = "#b4becd" })
    text(value, width - 18, y, { color = color, align = "right", box = { maxWidth = width - 150, ellipsis = true } })
end

local title_text = "Display text style demo"
ctx.font = "24px sans-serif"
local title_w, title_h = ctx:measureTextBox(title_text)

screen:beginFrame({ clear = "#080c12" })
ctx.fillStyle = "#1c2c40"
ctx:fillRect(0, 0, width, 48)
text(title_text, width / 2, 24, { size = 24, color = "#ffffff", align = "center", baseline = "middle" })

ctx.fillStyle = "#161c24"
ctx:fillRect(14, 66, width - 28, 104)
ctx.strokeStyle = "#506e96"
ctx:strokeRect(14.5, 66.5, width - 29, 103)
metric(82, "screen", string.format("%dx%d %s", width, height, info.format), "#60d2ff")
metric(110, "title", string.format("measureTextBox: %dx%d", title_w, title_h), "#ffc460")
metric(138, "value", "a long value is cut with an ellipsis at maxWidth", "#78e696")

local box_y = math.min(height - 106, 188)
ctx.fillStyle = "rgba(255, 255, 255, 0.14)"
ctx:fillRect(18, box_y, width - 36, 68)
text("Wrapped text breaks at spaces within maxWidth and stops after maxLines, "
    .. "ending the last visible line with an ellipsis when the paragraph does not fit.", 26, box_y + 4, {
        color = "#e6ebf0",
        box = { maxWidth = width - 52, wrap = true, maxLines = 3, ellipsis = true, lineHeight = 20 },
    })
screen:endFrame()
time.sleep_ms(1400)

screen:beginFrame()
ctx.fillStyle = "rgba(0, 0, 0, 0.7)"
ctx:fillRect(18, height - 34, width - 36, 20)
text("dirty present: footer only", width / 2, height - 24, { color = "#ffffff", align = "center", baseline = "middle" })
screen:endFrame()
time.sleep_ms(800)

print(TAG .. " PASS")
