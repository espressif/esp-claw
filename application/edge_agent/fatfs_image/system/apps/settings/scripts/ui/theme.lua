-- Shared geometry and styles for the Settings session.
local lvgl = require("lvgl")
local display_shape = require("display_shape")
local min, max, floor = math.min, math.max, math.floor
local M = {}

local DARK = {
    bg = "#080a0f", panel = "#191d25", sidebar = "#11151d", surface = "#353c49",
    active = "#1a3459", border = "#303640", text = "#f8faff", muted = "#a9b3c5", faint = "#8692a6",
    accent = "#70b5ff", success = "#59e6b2", connected = "#153933", warn = "#ffc35c", danger = "#ff7b88",
    wifi = "#287cff", display = "#ff9e25", sound = "#fd5674", time_lang = "#8964f9", about = "#607990",
    white = "#ffffff",
}

-- Board manager exposes the outline but not the pixel format.
local MONO_BOARD = "waveshare_ESP32_S3_RLCD_4_2"
function M.palette()
    local ok, bm = pcall(require, "board_manager")
    local board = ok and bm.get_board_info and bm.get_board_info()
    if not board or board.name ~= MONO_BOARD then return DARK end
    local c = { mono = true }
    for key in pairs(DARK) do c[key] = "#000000" end
    c.bg, c.panel, c.sidebar, c.active, c.connected, c.white = "#ffffff", "#ffffff", "#ffffff", "#ffffff", "#ffffff", "#ffffff"
    return c
end

local function metrics(frame)
    local w, h = frame.width, frame.height
    local d = min(w, h)
    local round = frame.shape == "circle"
    local split = not round and w >= 560 and h >= 360 and w * 4 >= h * 5
    local sx, sy, sw, sh = frame:safe_rect()
    local m = {
        width = w, height = h, round = round, split = split,
        safe_x = sx, safe_y = sy, safe_w = sw, safe_h = sh,
        narrow = sw < 200, tiny = d < 180,
    }
    -- Scale by the short edge. Keep text legible on low-resolution panels.
    local scale = min(1.65, d / 480)
    local function px(value, minimum)
        return max(minimum, floor(value * scale + 0.5))
    end
    m.gap = d <= 240 and 5 or px(14, 5)
    m.pad = px(22, 6)
    m.inset = px(21, 7)
    m.radius = px(23, 10)
    m.header_h = h <= 240 and not round and 36 or px(86, 34)
    m.row_h = px(63, 37)
    m.tap_slop = px(12, 6)
    m.btn_h = px(43, 28)
    m.badge = px(38, 21)
    m.slider_h = px(14, 7)
    m.font = px(21, w < 160 and 13 or 15)
    m.sub_font = px(17, m.narrow and 11 or 13)
    m.title_font = px(26, m.narrow and 15 or 18)
    m.hero_font = px(36, 20)
    m.sidebar_w = split and floor(w * 0.33) or 0
    m.x, m.y, m.w, m.h = m.sidebar_w, 0, w - m.sidebar_w, h
    if round then
        -- Header and list occupy separate chords. Keep the last row inside the lower arc.
        m.x, m.y, m.w = sx, frame:top_for(sw, m.header_h) or sy, sw
        m.h = sy + sh - m.y
        m.pad = 0
        m.gap, m.inset = px(10, 5), px(14, 7)
        m.badge = px(46, 25)
        m.font = px(25, 15)
        m.title_font = px(32, 18)
        m.sub_font = px(21, 12)
    elseif frame.radius > 0 then
        m.pad = max(m.pad, sx)
        m.y = max(0, sy - (m.header_h - m.btn_h) // 2)
        m.h = h - m.y
    elseif not split and h > w * 1.35 and w >= 360 then
        m.header_h = px(120, 72)
        m.row_h = px(86, 60)
    end
    m.inner_w = m.w - 2 * m.pad
    return m
end

function M.create(width, height, shape, c)
    local frame = display_shape.new(width, height, shape)
    local m = metrics(frame)
    local font = lvgl.font_load({ size = m.font, cache_size = 96 })
    local title = lvgl.font_load({ size = m.title_font, cache_size = 48 })
    local sub = lvgl.font_load({ size = m.sub_font, cache_size = 64 })
    local hero = lvgl.font_load({ size = m.hero_font, cache_size = 24 })
    lvgl.set_default_font(font)

    local motion = not c.mono and not m.tiny
    local press = motion and { props = { "bg_color", "bg_opa" }, duration = 90, easing = "ease_out" } or nil
    local defs = {
        bg = { bg_color = c.bg, pad = 0, border_width = 0 },
        card = { bg_color = c.panel, radius = m.radius, pad = 0, border_width = c.mono and 1 or 0, border_color = c.border },
        row = { bg_opa = 0, radius = m.radius, pad = 0, transition = press },
        active = { bg_color = c.active, radius = m.radius, border_width = c.mono and 2 or 0, border_color = c.accent },
        pressed = { bg_color = c.mono and c.bg or c.surface, bg_opa = 255, transition = press },
        btn = { bg_color = c.panel, text_color = c.text, radius = 999, pad = 0, border_width = c.mono and 1 or 0,
                border_color = c.text, transition = press },
        btn_accent = { bg_color = c.active, text_color = c.accent },
        btn_danger = { text_color = c.danger },
        text = { text_color = c.text },
        sub = { font = sub, text_color = c.muted },
        title = { font = title, text_color = c.text },
        hero = { font = hero, text_color = c.text },
        sw_main = { bg_color = c.mono and c.bg or c.surface, border_width = c.mono and 1 or 0, border_color = c.text },
        sw_checked = { bg_color = c.wifi, border_width = 0 },
        bar_bg = { bg_color = c.mono and c.bg or c.surface, radius = 999, border_color = c.text, border_width = c.mono and 1 or 0 },
        bar_ind = { bg_color = c.accent, radius = 999 },
        knob = { bg_color = c.white, border_color = c.text, border_width = c.mono and 1 or 0, pad = min(6, m.gap // 2) },
    }
    local st = {}
    for key, spec in pairs(defs) do st[key] = lvgl.style(spec) end
    return { frame = frame, M = m, C = c, st = st, font = font, sub_font = sub, title_font = title, hero_font = hero, motion = motion }
end

return M
