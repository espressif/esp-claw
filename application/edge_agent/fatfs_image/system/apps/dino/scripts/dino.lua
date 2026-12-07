local display = require("display")
local time = require("time")

local button_ok, button = pcall(require, "button")

local a = type(args) == "table" and args or {}

local function clamp(v, lo, hi)
    if v < lo then return lo end
    if v > hi then return hi end
    return v
end

local function num_arg(k, default)
    local v = a[k]
    if type(v) == "number" then return v end
    return default
end

local function str_arg(k, default)
    local v = a[k]
    if type(v) == "string" and v ~= "" then return v end
    return default
end

local function bool_arg(k, default)
    local v = a[k]
    if type(v) == "boolean" then return v end
    return default
end

local LOOK_PRESETS = {
    classic = { color = "gray", scale = 1.00 },
    chrome = { color = "gray", scale = 1.00 },
    mini_blue = { color = "blue", scale = 0.85 },
    big_orange = { color = "orange", scale = 1.25 },
}

local function rgb(r, g, b)
    return 0xFF000000 | (r << 16) | (g << 8) | b
end

local COLOR_PRESETS = {
    gray = {
        body = rgb(83, 83, 83),
        dark = rgb(55, 55, 55),
        highlight = rgb(120, 120, 120),
        belly = rgb(83, 83, 83),
        outline = rgb(45, 45, 45),
    },
    green = {
        body = rgb(55, 185, 80),
        dark = rgb(25, 105, 55),
        highlight = rgb(145, 235, 135),
        belly = rgb(225, 245, 170),
        outline = rgb(25, 65, 35),
    },
    red = {
        body = rgb(220, 70, 50),
        dark = rgb(150, 30, 25),
        highlight = rgb(250, 160, 120),
        belly = rgb(250, 210, 180),
        outline = rgb(90, 20, 15),
    },
    blue = {
        body = rgb(70, 145, 235),
        dark = rgb(35, 75, 160),
        highlight = rgb(160, 215, 255),
        belly = rgb(220, 240, 255),
        outline = rgb(20, 45, 100),
    },
    purple = {
        body = rgb(150, 95, 220),
        dark = rgb(90, 50, 145),
        highlight = rgb(215, 175, 255),
        belly = rgb(245, 225, 255),
        outline = rgb(60, 35, 105),
    },
    orange = {
        body = rgb(245, 135, 35),
        dark = rgb(165, 75, 20),
        highlight = rgb(255, 205, 115),
        belly = rgb(255, 235, 175),
        outline = rgb(95, 45, 15),
    },
}

local function rgb_arg(v, fallback)
    if type(v) == "table" and type(v.r) == "number" and type(v.g) == "number" and type(v.b) == "number" then
        return rgb(clamp(math.floor(v.r), 0, 255), clamp(math.floor(v.g), 0, 255), clamp(math.floor(v.b), 0, 255))
    end
    return fallback
end

local look = LOOK_PRESETS[str_arg("preset", "classic")] or LOOK_PRESETS.classic
local RUN_MS = math.floor(num_arg("run_ms", 0))
local FRAME_MS = clamp(math.floor(num_arg("frame_ms", 33)), 16, 1000)
local SCALE = clamp(num_arg("scale", look.scale), 0.70, 1.60)
local COLOR_NAME = str_arg("color", look.color)
local palette_base = COLOR_PRESETS[COLOR_NAME] or COLOR_PRESETS.gray
local PAL = {
    body = rgb_arg(a.body_color, palette_base.body),
    dark = rgb_arg(a.dark_color, palette_base.dark),
    highlight = rgb_arg(a.highlight_color, palette_base.highlight),
    belly = rgb_arg(a.belly_color, palette_base.belly),
    outline = rgb_arg(a.outline_color, palette_base.outline),
}

local GRAVITY = num_arg("gravity", 0.42)
local JUMP_V = num_arg("jump_v", -10.0)
local SCROLL_V0 = num_arg("scroll_v0", 2.1)
local SCROLL_MAX = num_arg("scroll_max", 3.4)
local SCROLL_ACC = num_arg("scroll_acc", 0.00030)
local SPAWN_MIN = math.floor(num_arg("spawn_min", 175))
local SPAWN_MAX = math.floor(num_arg("spawn_max", 300))
local FONT_SIZE_ARG = a.font_size
local INPUT_MODE = str_arg("input_mode", "auto")
local BUTTON_GPIO = a.button_gpio
if type(BUTTON_GPIO) ~= "number" then BUTTON_GPIO = a.key_gpio end
if type(BUTTON_GPIO) == "number" then BUTTON_GPIO = math.floor(BUTTON_GPIO) end
local BUTTON_ACTIVE_LEVEL = math.floor(num_arg("button_active_level", num_arg("key_active_level", 0)))
local BUTTON_LONG_PRESS_MS = math.floor(num_arg("button_long_press_ms", 1500))
local BUTTON_SHORT_PRESS_MS = math.floor(num_arg("button_short_press_ms", 180))
local ENABLE_TOUCH = bool_arg("enable_touch", INPUT_MODE ~= "button")
local ENABLE_BUTTON = bool_arg("enable_button", INPUT_MODE == "button" or INPUT_MODE == "both" or BUTTON_GPIO ~= nil)

local screen, open_err = display.open()
if not screen then
    print("[dino] ERROR: display init failed: " .. open_err.message)
    return
end
local screen_info = screen:info()

local ready = true
local W, H = screen_info.width, screen_info.height
if W <= 0 or H <= 0 then
    print("[dino] ERROR: invalid display size after init")
    pcall(screen.close, screen)
    return
end
local DEFAULT_FZ = clamp(math.floor(H / 12), 14, 24)
local FZ = clamp(math.floor(type(FONT_SIZE_ARG) == "number" and FONT_SIZE_ARG or DEFAULT_FZ), 12, 40)

local touch_enabled, button_handle = false, nil
local button_last_level = nil
local input_sources = {}

local function cleanup()
    if button_handle then
        pcall(button.off, button_handle)
        pcall(button.close, button_handle)
        button_handle = nil
    end
    if ready then
        pcall(screen.close, screen)
        ready = false
    end
end

local ctx

local function add_input_source(name)
    input_sources[#input_sources + 1] = name
end

local function init_touch_input()
    if not ENABLE_TOUCH or not screen_info.touch then return false end
    touch_enabled = true
    add_input_source("touch:display")
    return true
end

local function init_button_input()
    if not ENABLE_BUTTON and BUTTON_GPIO == nil then return false end
    if not button_ok then
        print("[dino] WARN: require(button) failed")
        return false
    end

    local handle, err = button.new(BUTTON_GPIO or 0, BUTTON_ACTIVE_LEVEL, BUTTON_LONG_PRESS_MS, BUTTON_SHORT_PRESS_MS)
    if not handle then
        print("[dino] WARN: button.new gpio=" .. tostring(BUTTON_GPIO or 0) .. " failed: " .. tostring(err))
        return false
    end

    button_handle = handle
    local level, level_err = button.get_key_level(button_handle)
    if level == nil then
        print("[dino] WARN: button.get_key_level failed: " .. tostring(level_err))
        pcall(button.close, button_handle)
        button_handle = nil
        return false
    end

    button_last_level = level
    add_input_source("button:gpio" .. tostring(BUTTON_GPIO or 0))
    return true
end

local function init_input()
    init_touch_input()
    init_button_input()

    if #input_sources == 0 then
        print("[dino] ERROR: no input source available; enable touch or pass button_gpio")
        cleanup()
        return false
    end

    return true
end

math.randomseed(math.floor(time.millis()) & 0x7fffffff)

local function rnd(lo, hi)
    return math.random(lo, hi)
end

local BASE_W, BASE_H = 48, 44
local DW = math.floor(BASE_W * SCALE + 0.5)
local DH = math.floor(BASE_H * SCALE + 0.5)
local DX = math.floor(num_arg("dino_x", 34))
local SEA_H = 24
local TOP_SAFE = math.floor(num_arg("top_safe", clamp(math.floor(H * 0.12), 18, 30)))
local GROUND_MARGIN = math.floor(num_arg("ground_margin", clamp(math.floor(H * 0.11), 22, 34)))
local GY = H - GROUND_MARGIN
local GH = H - GY

local dino_y, dino_vy, on_ground
local obs, gulls, palms, decor, bubbles = {}, {}, {}, {}, {}
local scroll_px, next_spawn, speed, anim_t
local score, best, over = 0, 0, false

local THEME = {
    sky = rgb(247, 244, 235),
    sun = rgb(255, 196, 82),
    sun_center = rgb(255, 215, 126),
    dune_far = rgb(235, 226, 206),
    dune_near = rgb(222, 207, 176),
    sand = rgb(246, 231, 199),
    sand_mark = rgb(216, 191, 145),
    sand_edge = rgb(236, 214, 174),
    ink = rgb(35, 47, 43),
    muted = rgb(112, 119, 105),
    cactus = rgb(45, 116, 82),
    cactus_light = rgb(86, 151, 104),
    shadow = rgb(190, 166, 126),
    shadow_air = rgb(224, 205, 170),
    card = rgb(255, 252, 244),
    accent = rgb(229, 91, 67),
    best_border = rgb(222, 213, 195),
    run_label = rgb(191, 205, 178),
    overlay_border = rgb(218, 205, 181),
    overlay_shadow = rgb(205, 190, 163),
}
local FRAME_OPTIONS = { clear = THEME.sky }
local STROKE_WIDTH = 1
local STROKE_INSET = STROKE_WIDTH / 2

local fill_color
local function set_fill(color)
    if color ~= fill_color then
        ctx.fillStyle = color
        fill_color = color
    end
end
local function fr(x, y, w, h, color) set_fill(color); ctx:fillRect(x, y, w, h) end
local function fc(x, y, r, color) set_fill(color); ctx:fillCircle(x, y, r) end
local function frr(x, y, w, h, r, color) set_fill(color); ctx:fillRoundRect(x, y, w, h, r) end
local function ft(x1, y1, x2, y2, x3, y3, color) set_fill(color); ctx:fillTriangle(x1, y1, x2, y2, x3, y3) end
local function srr(x, y, w, h, r, color)
    if w <= 0 or h <= 0 then return end
    ctx.strokeStyle = color
    ctx:strokeRoundRect(x + STROKE_INSET, y + STROKE_INSET, w - STROKE_WIDTH, h - STROKE_WIDTH, r - STROKE_INSET)
end
-- Pixel centers sit at .5, so offsetting integer endpoints keeps 1 px lines crisp.
local function ln(x1, y1, x2, y2) ctx:line(x1 + 0.5, y1 + 0.5, x2 + 0.5, y2 + 0.5) end

local function init_decor()
    gulls, palms, decor, bubbles = {}, {}, {}, {}
    for i = 1, 4 do gulls[i] = { x = rnd(0, W), y = rnd(24, 78), s = rnd(10, 18), v = (18 + rnd(0, 18)) / 100 } end
    for i = 1, 8 do decor[i] = { x = rnd(0, W * 2), t = rnd(0, 2) } end
end

local function reset()
    dino_y, dino_vy, on_ground = GY - DH, 0, true
    obs = {}
    scroll_px, next_spawn, speed, anim_t = 0, 160, SCROLL_V0, 0
    score, over = 0, false
end

local function consume_press()
    local pressed = false
    for event in screen:events() do
        if event.type == "down" and touch_enabled then
            pressed = true
        end
    end

    if button_handle then
        local level, level_err = button.get_key_level(button_handle)
        if level == nil then
            print("[dino] ERROR: button.get_key_level failed: " .. tostring(level_err))
            return nil
        end

        pressed = pressed or (level == BUTTON_ACTIVE_LEVEL and button_last_level ~= BUTTON_ACTIVE_LEVEL)
        button_last_level = level
    end

    return pressed
end

local function input()
    local pressed = consume_press()
    if pressed == nil then return end
    if over then
        if pressed then return "restart" end
        return
    end
    if pressed and on_ground then
        dino_vy = JUMP_V
        on_ground = false
    end
end

local function spawn_obstacle()
    local kind = rnd(1, 3)
    if kind == 1 then
        local w, h = rnd(14, 18), rnd(28, 42)
        obs[#obs + 1] = { x = W + 6, y = GY - h, w = w, h = h, kind = "cactus", scored = false, seed = rnd(0, 6) }
    elseif kind == 2 then
        local w, h = rnd(24, 34), rnd(24, 38)
        obs[#obs + 1] = { x = W + 6, y = GY - h, w = w, h = h, kind = "cactus_pair", scored = false, seed = rnd(0, 5) }
    else
        local w, h = rnd(38, 48), rnd(20, 30)
        obs[#obs + 1] = { x = W + 6, y = GY - h, w = w, h = h, kind = "cactus_cluster", scored = false, seed = rnd(0, 5) }
    end
end

local function step(df)
    anim_t = anim_t + df
    if over then return end

    speed = clamp(speed + SCROLL_ACC * df, SCROLL_V0, SCROLL_MAX)
    if not on_ground then
        dino_vy = dino_vy + GRAVITY * df
        dino_y = dino_y + dino_vy * df
        if dino_y >= GY - DH then
            dino_y, dino_vy, on_ground = GY - DH, 0, true
        end
    end

    local sv = speed * df
    scroll_px = scroll_px + sv
    for i = #obs, 1, -1 do
        local o = obs[i]
        o.x = o.x - sv
        if (not o.scored) and (o.x + o.w) < DX then
            o.scored = true
            score = score + 1
            if score > best then best = score end
        end
        if o.x + o.w < -24 then table.remove(obs, i) end
    end

    next_spawn = next_spawn - sv
    if next_spawn <= 0 then
        spawn_obstacle()
        next_spawn = rnd(SPAWN_MIN, SPAWN_MAX)
    end

    for _, g in ipairs(gulls) do
        g.x = g.x - g.v * df
        if g.x < -12 then
            g.x, g.y, g.s = W + rnd(0, 80), rnd(24, 78), rnd(10, 18)
        end
    end
    for _, p in ipairs(palms) do
        p.x = p.x - 0.55 * df
        if p.x < -30 then p.x, p.h = W + rnd(10, 140), rnd(30, 50) end
    end
    for _, d in ipairs(decor) do
        d.x = d.x - sv * 0.85
        if d.x < -12 then d.x, d.t = W + rnd(30, 200), rnd(0, 2) end
    end
    for _, bubble in ipairs(bubbles) do
        bubble.y = bubble.y - bubble.vy * df
        if bubble.y < GY - SEA_H - 2 then bubble.y, bubble.x, bubble.r = GY - 1, rnd(0, W), rnd(1, 3) end
    end

    local dx1, dy1 = DX + math.floor(DW * 0.18), dino_y + math.floor(DH * 0.20)
    local dx2, dy2 = DX + DW - math.floor(DW * 0.18), dino_y + DH - math.floor(DH * 0.12)
    for i = 1, #obs do
        local o = obs[i]
        if dx1 < o.x + o.w - 2 and dx2 > o.x + 2 and dy1 < o.y + o.h and dy2 > o.y + 2 then
            over = true
            break
        end
    end
end

local function draw_bg()
    fc(W - 48, TOP_SAFE + 50, 25, THEME.sun)
    fc(W - 48, TOP_SAFE + 50, 17, THEME.sun_center)

    local far_y = GY - 50
    ft(0, GY, math.floor(W * 0.27), far_y, math.floor(W * 0.58), GY, THEME.dune_far)
    ft(math.floor(W * 0.38), GY, math.floor(W * 0.72), far_y - 8, W, GY, THEME.dune_far)
    ft(0, GY, math.floor(W * 0.42), GY - 28, math.floor(W * 0.77), GY, THEME.dune_near)
    ft(math.floor(W * 0.62), GY, math.floor(W * 0.86), GY - 30, W, GY, THEME.dune_near)

    ctx.strokeStyle = THEME.muted
    for _, g in ipairs(gulls) do
        local x, y, s = math.floor(g.x), math.floor(g.y), g.s
        ln(x, y + 8, x + 4, y + 4)
        ln(x + 4, y + 4, x + 8, y + 4)
        ln(x + 8, y + 4, x + 12, y)
        ln(x + 12, y, x + s, y)
        ln(x + s, y, x + s + 6, y + 5)
        ln(x + s + 6, y + 5, x + s + 12, y + 5)
        ln(x + s + 12, y + 5, x + s + 16, y + 8)
    end
end

local function draw_ground()
    if GH > 0 then fr(0, GY, W, GH, THEME.sand) end
    fr(0, GY, W, 2, THEME.ink)
    fr(0, GY + 8, W, 1, THEME.sand_edge)
    for _, d in ipairs(decor) do
        local x = math.floor(d.x)
        local y = GY + 9 + (d.t * 4)
        if d.t == 0 then
            fr(x, y, 8, 1, THEME.sand_mark)
        elseif d.t == 1 then
            fr(x, y, 3, 1, THEME.sand_mark)
            fr(x + 6, y, 6, 1, THEME.sand_mark)
        else
            fr(x, y, 2, 2, THEME.sand_mark)
        end
    end
    local off = math.floor(scroll_px) % 28
    for x = -off, W, 28 do fr(x, GY + 18, 10, 1, THEME.sand_mark) end
end

local function block(x, y, px, py, pw, ph)
    ctx:fillRect(x + math.floor(px * SCALE + 0.5), y + math.floor(py * SCALE + 0.5),
        math.max(1, math.floor(pw * SCALE + 0.5)), math.max(1, math.floor(ph * SCALE + 0.5)))
end

local function draw_dino(x, y)
    local leg = on_ground and (math.floor(anim_t / 4) % 2) or 2

    -- Tail: stepped blocks keep the silhouette pixelated while staying editable.
    set_fill(PAL.body)
    block(x, y, 0, 18, 3, 11)
    block(x, y, 3, 22, 5, 8)
    block(x, y, 8, 25, 6, 7)
    block(x, y, 14, 28, 6, 6)

    -- Body and chest.
    block(x, y, 10, 23, 20, 11)
    block(x, y, 15, 18, 17, 12)
    block(x, y, 20, 14, 12, 10)
    block(x, y, 24, 11, 8, 7)

    -- Neck and head.
    block(x, y, 28, 4, 8, 19)
    block(x, y, 31, 0, 18, 12)
    block(x, y, 34, 12, 15, 7)
    block(x, y, 40, 19, 8, 2)

    -- Chrome-Dino style negative pixels: eye and mouth notch.
    set_fill(THEME.sky)
    block(x, y, 34, 4, 3, 3)
    block(x, y, 41, 12, 8, 4)

    -- Small arm.
    set_fill(PAL.body)
    block(x, y, 31, 24, 8, 3)
    block(x, y, 38, 27, 3, 4)

    -- Belly/hip mass.
    block(x, y, 18, 32, 14, 4)

    -- Running legs. Each frame is still procedural parts, not a sprite bitmap.
    if leg == 0 then
        block(x, y, 14, 35, 5, 8)
        block(x, y, 11, 42, 8, 2)
        block(x, y, 27, 35, 4, 6)
        block(x, y, 27, 40, 7, 2)
    elseif leg == 1 then
        block(x, y, 14, 35, 4, 6)
        block(x, y, 14, 40, 7, 2)
        block(x, y, 27, 35, 5, 8)
        block(x, y, 27, 42, 8, 2)
    else
        block(x, y, 15, 35, 4, 7)
        block(x, y, 27, 35, 4, 7)
    end
end

local function draw_shadow(cx)
    if on_ground then
        fr(cx - math.floor(DW * 0.42), GY + 3, math.floor(DW * 0.84), 2, THEME.shadow)
    else
        fr(cx - math.floor(DW * 0.28), GY + 4, math.floor(DW * 0.56), 1, THEME.shadow_air)
    end
end

local function draw_cactus_part(x, base, h, w)
    fr(x, base - h, w, h, THEME.cactus)
    fr(x + 1, base - h + 2, math.min(2, w - 1), h - 4, THEME.cactus_light)
    fr(x - 5, base - math.floor(h * 0.58), 5, 4, THEME.cactus)
    fr(x - 7, base - math.floor(h * 0.72), 3, 10, THEME.cactus)
    fr(x + w, base - math.floor(h * 0.42), 5, 4, THEME.cactus)
    fr(x + w + 3, base - math.floor(h * 0.58), 3, 9, THEME.cactus)
end

local function draw_cactus(o)
    local x, y, w, h = math.floor(o.x), o.y, o.w, o.h
    local base = y + h
    if o.kind == "cactus_pair" then
        draw_cactus_part(x + 2, base, h, 5)
        draw_cactus_part(x + w - 9, base, math.max(18, h - 7), 5)
    elseif o.kind == "cactus_cluster" then
        draw_cactus_part(x + 4, base, h, 5)
        draw_cactus_part(x + 17, base, math.max(16, h - 8), 5)
        draw_cactus_part(x + 30, base, math.max(18, h - 3), 5)
    else
        draw_cactus_part(x + (w // 2) - 3, base, h, 6)
    end
end

local function draw_obstacles()
    for i = 1, #obs do
        draw_cactus(obs[i])
    end
end

local SCORE_FONT = FZ .. "px sans-serif"
local LABEL_FONT = math.max(10, FZ - 7) .. "px sans-serif"

local function draw_hud()
    local y = TOP_SAFE
    local left_w = math.min(120, math.floor(W * 0.34))
    local right_w = math.min(110, math.floor(W * 0.31))
    frr(10, y, left_w, FZ + 19, 9, THEME.card)
    srr(10, y, left_w, FZ + 19, 9, THEME.best_border)
    ctx.textAlign = "left"
    ctx.font = LABEL_FONT
    set_fill(THEME.muted)
    ctx:fillText("BEST", 19, y + 4)
    ctx.font = SCORE_FONT
    set_fill(THEME.ink)
    ctx:fillText(string.format("%05d", best), 19, y + 13)

    local rx = W - right_w - 10
    frr(rx, y, right_w, FZ + 19, 9, THEME.ink)
    ctx.font = LABEL_FONT
    set_fill(THEME.run_label)
    ctx:fillText("RUN", rx + 10, y + 4)
    ctx.font = SCORE_FONT
    set_fill(THEME.card)
    ctx:fillText(string.format("%05d", score), rx + 10, y + 13)
end

local TITLE_LINES = { "DINO DASH", "TAP OR PRESS TO JUMP" }
local over_lines = { "RUN COMPLETE", "", "TAP OR PRESS TO RETRY" }
local title_width, over_width, over_score

local function overlay_width(lines)
    local max_w = 0
    for _, text in ipairs(lines) do
        local tw = ctx:measureTextBox(text)
        max_w = math.max(max_w, tw)
    end
    return math.min(W - 10, max_w + 40)
end

local function overlay_center(lines, bw)
    local lh = FZ + 8
    local bh = #lines * lh + 12
    local bx = (W - bw) // 2
    local by = (H - bh) // 2
    if bw > 0 then
        frr(bx + 4, by + 5, bw, bh, 13, THEME.overlay_shadow)
        frr(bx, by, bw, bh, 13, THEME.card)
        srr(bx, by, bw, bh, 13, THEME.overlay_border)
    end
    ctx.textAlign = "center"
    set_fill(THEME.ink)
    for i, text in ipairs(lines) do
        ctx:fillText(text, bx + bw / 2, by + 6 + (i - 1) * lh)
    end
end

local function draw_game_over()
    if over_score ~= score then
        over_lines[2] = string.format("SCORE  %05d", score)
        over_width = overlay_width(over_lines)
        over_score = score
    end
    overlay_center(over_lines, over_width)
end

local function render()
    draw_bg()
    draw_ground()
    draw_obstacles()
    draw_shadow(DX + DW // 2)
    draw_dino(DX, math.floor(dino_y))
    draw_hud()
    if score == 0 and on_ground and #obs == 0 then overlay_center(TITLE_LINES, title_width) end
    if over then
        draw_game_over()
    end
    screen:endFrame()
end

if not init_input() then return end
init_decor()
reset()
print(string.format(
    "[dino] ready %dx%d input=%s preset=%s color=%s scale=%.2f run_ms=%d",
    W, H, table.concat(input_sources, "+"), str_arg("preset", "classic"), COLOR_NAME, SCALE, RUN_MS
))

local ok2, err2 = xpcall(function()
    ctx = screen:getContext("2d")
    ctx.lineWidth = STROKE_WIDTH
    ctx.lineCap = "round"
    ctx.textBaseline = "top"
    ctx.font = SCORE_FONT
    title_width = overlay_width(TITLE_LINES)
    local t0 = time.millis()
    while true do
        if RUN_MS > 0 and (time.millis() - t0) >= RUN_MS then break end
        local started = time.millis()
        local dt = screen:beginFrame(FRAME_OPTIONS)
        local df = math.min(3, dt / FRAME_MS)
        if input() == "restart" then reset() end
        step(df)
        render()
        local rest = FRAME_MS - (time.millis() - started)
        if rest > 0 then time.sleep_ms(rest) end
    end
end, tostring)

cleanup()
if not ok2 then print("[dino] ERROR: " .. tostring(err2)) end
print("[dino] done")
