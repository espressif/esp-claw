local display = require("display")
local time = require("time")

local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local width, height = screen.width, screen.height
print(string.format("[display_demo] screen ready: %dx%d", width, height))

local function show(ms)
    screen:endFrame()
    time.sleep_ms(ms)
end

local function rad(degrees)
    return degrees * math.pi / 180
end

local fg, accent, cyan, green = "#f5f4ee", "#ffa03c", "#48d0eb", "#58d27c"

screen:beginFrame({ clear = "#0c121c" })
ctx.textAlign = "center"
ctx.textBaseline = "top"
ctx.font = "24px sans-serif"
ctx.fillStyle = fg
local title_h = select(2, ctx:measureTextBox("Lua Display Demo"))
ctx:fillText("Lua Display Demo", width / 2, 16)
ctx.font = "16px sans-serif"
ctx.fillStyle = accent
ctx:fillText("primitives + frame API", width / 2, 22 + title_h)
-- Pixel centers sit at .5: a 1 px stroke on y = 72.5 covers exactly row 72.
ctx.strokeStyle = "#5078a0"
ctx:strokeRect(12.5, 12.5, width - 25, height - 25)
ctx.strokeStyle = "#28465f"
ctx:line(20, 72.5, width - 20, 72.5)
ctx.fillStyle = cyan
ctx:fillRect(20, 92, 56, 36)
ctx.strokeStyle = fg
ctx:strokeRect(20.5, 92.5, 55, 35)
ctx.fillStyle = accent
ctx:fillCircle(110, 110, 18)
ctx.lineWidth = 2
ctx:strokeCircle(110, 110, 23)
ctx.strokeStyle = "#eb5a5a"
ctx.lineWidth = 3
ctx.lineCap = "round"
ctx:line(142, 92, 196, 128)
ctx.strokeStyle = green
ctx.lineWidth = 2
ctx.lineJoin = "round"
ctx:beginPath()
ctx:moveTo(212, 90)
ctx:lineTo(252, 126)
ctx:lineTo(220, 136)
ctx:closePath()
ctx:stroke()
ctx.fillStyle = "#6e82fa"
ctx:fillTriangle(262, 92, 298, 126, 278, 138)
ctx.strokeStyle = "#ffcd5a"
ctx:strokeRoundRect(19, 149, 90, 48, 9)
ctx.fillStyle = "#4068ff"
ctx:fillRoundRect(122, 148, 92, 50, 12)
ctx.strokeStyle = "#fa788c"
ctx.lineWidth = 1
ctx:strokeCircle(244, 172, 17.5)
ctx.fillStyle = "#50c896"
ctx:fillCircle(292, 172, 12)
ctx.strokeStyle = "#ffb446"
ctx.lineWidth = 5
ctx:strokeArc(56, 218, 18, rad(-90), rad(210))
ctx.lineCap = "butt"
ctx.lineJoin = "miter"
ctx.lineWidth = 1
ctx:save()
ctx:translate(100, 200)
ctx:beginPath()
ctx:rect(0, 0, 44, 36)
ctx:clip()
ctx.fillStyle = "rgba(88, 210, 124, 0.5)"
ctx:fillRect(-10, -10, 64, 56)
ctx:restore()
ctx.fillStyle = "#d2dce4"
ctx.textBaseline = "middle"
ctx:fillText(string.format("%dx%d", width, height), width / 2, height - 32)
show(1200)

local w, h = width, height
screen:beginFrame()
local sky = ctx:createLinearGradient(0, 0, 0, h)
sky:addColorStop(0, "#1c2448")
sky:addColorStop(1, "#461a52")
ctx.fillStyle = sky
ctx:fillRect(0, 0, w, h)
local glow = ctx:createRadialGradient(w * 0.3, h * 0.35, 0, w * 0.3, h * 0.35, h * 0.22)
glow:addColorStop(0, "#ffe08c")
glow:addColorStop(0.6, "#ff6e46")
glow:addColorStop(1, "rgba(120, 32, 80, 0)")
ctx.fillStyle = glow
ctx:fillCircle(w * 0.3, h * 0.35, h * 0.22)
ctx.lineWidth = 8
ctx.lineCap = "round"
ctx.strokeStyle = cyan
ctx:strokeArc(w * 0.72, h * 0.35, h * 0.18, rad(-90), rad(160))
ctx.lineCap = "butt"
ctx.strokeStyle = "rgba(255, 255, 255, 0.25)"
ctx:strokeArc(w * 0.72, h * 0.35, h * 0.18, rad(160), rad(270))
local star = {}
for i = 0, 9 do
    local a, r = -math.pi / 2 + i * math.pi / 5, i % 2 == 0 and h * 0.16 or h * 0.07
    star[i * 2 + 1], star[i * 2 + 2] = w * 0.3 + r * math.cos(a), h * 0.75 + r * math.sin(a)
end
local star_fill = ctx:createLinearGradient(w * 0.2, h * 0.6, w * 0.4, h * 0.9)
star_fill:addColorStop(0, "#ffc800")
star_fill:addColorStop(1, "#ff3ca0")
ctx.fillStyle = star_fill
ctx:fillPolygon(star)
ctx.strokeStyle = green
ctx.lineWidth = 4
ctx.lineCap = "round"
ctx:beginPath()
ctx:moveTo(w * 0.55, h * 0.9)
ctx:bezierCurveTo(w * 0.65, h * 0.5, w * 0.8, h, w * 0.95, h * 0.6)
ctx:stroke()
ctx.lineWidth = 1
ctx.lineCap = "butt"
show(1500)

screen:beginFrame({ clear = "#080a0e" })
ctx.textAlign = "center"
ctx.textBaseline = "middle"
for i = 0, 5 do
    local y, r, g, b = 20 + i * 34, 40 + i * 30, 120 + i * 18, 220 - i * 22
    local color = string.format("rgb(%d, %d, %d)", r, g, b)
    ctx.fillStyle = color
    ctx:fillRect(18, y, width - 36, 22)
    ctx.fillStyle = "#ffffff"
    ctx:fillText(color, width / 2, y + 11)
end
show(1200)
print("[display_demo] done")
