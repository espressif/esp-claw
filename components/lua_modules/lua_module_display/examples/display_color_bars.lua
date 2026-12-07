-- Uses the panel's own format; raw blit declares its source pixel format.
local time = require("time")
local display = require("display")

local TAG = "[display_color_bars]"
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local screen_info = screen:info()
local width = screen_info.width
local height = screen_info.height
local active_format = screen_info.format
local active_bpp = active_format == "rgb565" and 2 or 3

print(string.format("%s active format=%s bpp=%d size=%dx%d", TAG, active_format, active_bpp, width, height))

local function css(c)
    return string.format("#%02x%02x%02x", c.r, c.g, c.b)
end

local function draw_border(x, y, w, h)
    ctx.strokeStyle = "#c8c8c8"
    ctx:strokeRect(x - 0.5, y - 0.5, w + 1, h + 1)
end

local function draw_bar_label(x, y, text)
    ctx.font = "12px sans-serif"
    ctx.fillStyle = "#dce2e8"
    ctx.textAlign = "left"
    ctx.textBaseline = "top"
    ctx:fillText(text, x, y)
end

-- Horizontal gradient bar rendered via fillRect. Each column samples the
-- gradient at value `channel_fn(v)` where v sweeps from 0 to max_val.
--
-- With max_val=255 the difference between RGB565 and RGB888 is subtle in the
-- middle of the range but shows up as slight banding in low blue/red areas.
-- With max_val<32 the 5-bit R/B channels collapse the gradient into a handful
-- of bands, making the format difference obvious at a glance.
local function draw_channel_bar(x, y, w, h, channel_fn, max_val, label)
    for i = 0, w - 1 do
        local v = math.floor(i * max_val / math.max(1, w - 1))
        ctx.fillStyle = css(channel_fn(v))
        ctx:fillRect(x + i, y, 1, h)
    end
    draw_border(x, y, w, h)
    draw_bar_label(x, y + h + 2, label)
end

local function pack_rgb565(r, g, b)
    local value = math.floor(r / 8) * 2048 + math.floor(g / 4) * 32 + math.floor(b / 8)
    return string.char(value % 256, math.floor(value / 256) % 256)
end

local function pack_rgb888(r, g, b)
    return string.char(r, g, b)
end

-- Build source pixels in the declared blit format, independent of panel order.
local function make_gradient_block(w, h, channel_fn, max_val)
    local pack = (active_format == "rgb888") and pack_rgb888 or pack_rgb565
    local row_parts = {}
    for i = 0, w - 1 do
        local v = math.floor(i * max_val / math.max(1, w - 1))
        local c = channel_fn(v)
        row_parts[#row_parts + 1] = pack(c.r, c.g, c.b)
    end
    local row = table.concat(row_parts)
    return string.rep(row, h)
end

local function draw_raw_bar(x, y, w, h, channel_fn, max_val, label)
    local block = make_gradient_block(w, h, channel_fn, max_val)
    ctx:blit(x, y, block, {
        width = w,
        height = h,
        format = active_format,
    })
    draw_border(x, y, w, h)
    draw_bar_label(x, y + h + 2, label)
end

local function draw_title(text, y, size)
    ctx.font = size .. "px sans-serif"
    ctx.fillStyle = "#ffffff"
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx:fillText(text, width / 2, y)
end

screen:beginFrame({ clear = "#080c14" })
draw_title(string.format("Color Bars  format=%s  bpp=%d", active_format, active_bpp), 13, 14)

local bar_x = 12
local bar_w = width - 24
-- 7 bars + captions must fit under the title (24px) and above a bottom
-- padding (12px). Bar height scales with the panel; caption gap is 14px.
local bar_h = math.max(16, math.floor((height - 24 - 12 - 7 * 14) / 7))
if bar_h > 32 then
    bar_h = 32
end
local gap = bar_h + 14
local y = 26

draw_channel_bar(bar_x, y, bar_w, bar_h,
    function(v) return { r = v, g = 0, b = 0 } end, 255, "R 0..255")
y = y + gap

draw_channel_bar(bar_x, y, bar_w, bar_h,
    function(v) return { r = 0, g = v, b = 0 } end, 255, "G 0..255")
y = y + gap

draw_channel_bar(bar_x, y, bar_w, bar_h,
    function(v) return { r = 0, g = 0, b = v } end, 255, "B 0..255")
y = y + gap

draw_channel_bar(bar_x, y, bar_w, bar_h,
    function(v) return { r = v, g = v, b = v } end, 255, "Gray 0..255")
y = y + gap

-- Dark gradients: RGB565 crushes the low nibble of red/blue so these bars
-- degrade into ~4 visible bands, whereas RGB888 keeps a smooth ramp.
draw_channel_bar(bar_x, y, bar_w, bar_h,
    function(v) return { r = 0, g = 0, b = v } end, 31, "Dark B 0..31 (5-bit test)")
y = y + gap

draw_channel_bar(bar_x, y, bar_w, bar_h,
    function(v) return { r = v, g = 0, b = 0 } end, 31, "Dark R 0..31 (5-bit test)")
y = y + gap

-- Native-format blit: exercises the panel-format path without the
-- fillRect fast path. Rendered pattern must match the earlier gray bar.
if y + bar_h + 12 <= height then
    draw_raw_bar(bar_x, y, bar_w, bar_h,
        function(v) return { r = v, g = v, b = v } end, 255,
        string.format("Raw blit %s", active_format))
end

screen:endFrame()

time.sleep_ms(3000)

screen:beginFrame({ clear = "#000000" })
draw_title(string.format("color_bars %s PASS", active_format), height / 2, 20)
screen:endFrame()

print(TAG .. " PASS format=" .. active_format)
