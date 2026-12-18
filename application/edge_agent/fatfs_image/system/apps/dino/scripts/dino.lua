local display = require("display")
local time = require("time")
local audio_ok, audio = pcall(require, "audio")
local ipc_ok, thread = pcall(require, "thread")
local ipc = ipc_ok and thread.ipc or nil

local button_ok, button = pcall(require, "button")
local shape_ok, display_shape = pcall(require, "display_shape")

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
    classic = { color = "green", scale = 1.00 },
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

local BOARD_BUTTON_MAP = {
    esp32_p4_eye = { gpio = 3, active_level = 0 },
    eda_ai_gamebox = { gpio = 9, active_level = 0 },
    anyboard = { gpio = 41, active_level = 0 },
}
local CHIP_BUTTON_MAP = {
    esp32c5 = 28,
    esp32p4 = 35,
    esp32c3 = 9,
    esp32c6 = 9,
}

local function resolve_default_button()
    local ok, bm = pcall(require, "board_manager")
    if ok and type(bm) == "table" and type(bm.get_board_info) == "function" then
        local info = bm.get_board_info()
        if type(info) == "table" then
            local mapped = BOARD_BUTTON_MAP[info.name]
            if mapped then
                return mapped.gpio, mapped.active_level
            end
            local chip_gpio = CHIP_BUTTON_MAP[string.lower(info.chip or "")]
            if chip_gpio ~= nil then
                return chip_gpio, 0
            end
        end
    end
    return 0, 0
end

local DEFAULT_BUTTON_GPIO, DEFAULT_BUTTON_ACTIVE_LEVEL = resolve_default_button()
local look = LOOK_PRESETS[str_arg("preset", "classic")] or LOOK_PRESETS.classic
local RUN_MS = math.floor(num_arg("run_ms", 0))
local FRAME_MS = clamp(math.floor(num_arg("frame_ms", 33)), 16, 1000)
local COLOR_NAME = str_arg("color", look.color)
local palette_base = COLOR_PRESETS[COLOR_NAME] or COLOR_PRESETS.gray
local PAL = {
    body = rgb_arg(a.body_color, palette_base.body),
    dark = rgb_arg(a.dark_color, palette_base.dark),
    highlight = rgb_arg(a.highlight_color, palette_base.highlight),
    belly = rgb_arg(a.belly_color, palette_base.belly),
    outline = rgb_arg(a.outline_color, palette_base.outline),
}

local FONT_SIZE_ARG = a.font_size
local INPUT_MODE = str_arg("input_mode", "auto")
local HAS_BUTTON_ARG = type(a.button_gpio) == "number" or type(a.key_gpio) == "number"
local BUTTON_GPIO = a.button_gpio
if type(BUTTON_GPIO) ~= "number" then BUTTON_GPIO = a.key_gpio end
if type(BUTTON_GPIO) == "number" then
    BUTTON_GPIO = math.floor(BUTTON_GPIO)
else
    BUTTON_GPIO = DEFAULT_BUTTON_GPIO
end
local BUTTON_ACTIVE_LEVEL = math.floor(num_arg("button_active_level", num_arg("key_active_level", DEFAULT_BUTTON_ACTIVE_LEVEL)))
local BUTTON_LONG_PRESS_MS = math.floor(num_arg("button_long_press_ms", 1500))
local BUTTON_SHORT_PRESS_MS = math.floor(num_arg("button_short_press_ms", 180))
local ENABLE_TOUCH = bool_arg("enable_touch", INPUT_MODE ~= "button")
local ENABLE_BUTTON = bool_arg("enable_button", INPUT_MODE == "button" or INPUT_MODE == "both" or HAS_BUTTON_ARG)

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

local frame_shape = shape_ok and display_shape.new(W, H) or {
    span = function(_, _, _) return 0, W end,
    safe_rect = function(_) return 0, 0, W, H end,
}
local safe_x, safe_y, safe_w, safe_h = frame_shape:safe_rect()
local TOP_SAFE = math.floor(num_arg("top_safe", math.max(safe_y + 4, clamp(math.floor(H * 0.04), 6, 24))))
local GROUND_MARGIN = math.floor(num_arg("ground_margin", math.max(H - (safe_y + safe_h) + 8, clamp(math.floor(H * 0.13), 18, 48))))
local GY = H - GROUND_MARGIN
local GH = H - GY
local play_h = math.max(80, GY - TOP_SAFE)

-- Adapt sprite scale, fonts, and physics to panel dimensions while respecting user overrides.
local AUTO_SCALE = clamp(math.min(play_h / 195, W / 240), 0.55, 1.80)
local SCALE = clamp(num_arg("scale", look.scale * AUTO_SCALE), 0.50, 2.20)
local OBS_SCALE = clamp(SCALE, 0.55, 1.80)
local BG_SCALE = clamp(math.min(W, H) / 240, 0.65, 1.80)
local BASE_W, BASE_H = 48, 44
local DW = math.floor(BASE_W * SCALE + 0.5)
local DH = math.floor(BASE_H * SCALE + 0.5)
local DX = math.floor(num_arg("dino_x", math.max(safe_x + math.floor(8 * AUTO_SCALE), math.floor(W * 0.10))))

local LABEL_FZ = clamp(math.floor(math.min(H / 22, W / 16)), 8, 14)
local DEFAULT_SCORE_FZ = clamp(math.floor(math.min(H / 14, W / 12)), 11, 24)
local SCORE_FZ = clamp(math.floor(type(FONT_SIZE_ARG) == "number" and FONT_SIZE_ARG or DEFAULT_SCORE_FZ), 10, 32)
local TITLE_FZ = clamp(math.floor(math.min(H / 11, W / 10)), 13, 28)
local SUB_FZ = clamp(math.floor(math.min(H / 18, W / 14)), 9, 16)
local hud_card_h = LABEL_FZ + SCORE_FZ + (H < 200 and 10 or 14)

local avail_jump = math.max(52, GY - TOP_SAFE - hud_card_h - DH - 4)
local jump_scale = clamp(avail_jump / 120, 0.45, 2.20)
local GRAVITY = num_arg("gravity", 0.42 * jump_scale)
local JUMP_V = num_arg("jump_v", -10.0 * jump_scale)
local max_jump_h = (JUMP_V * JUMP_V) / (2 * math.max(0.05, GRAVITY))
local MAX_OBS_H = math.max(14, math.floor(max_jump_h * 0.55))

local run_scale = clamp(W / 320, 0.55, 2.40)
local SCROLL_V0 = num_arg("scroll_v0", 2.1 * run_scale)
local SCROLL_MAX = num_arg("scroll_max", 3.4 * run_scale)
local SCROLL_ACC = num_arg("scroll_acc", 0.00030 * run_scale)
local SPAWN_MIN = math.floor(num_arg("spawn_min", math.max(90, math.floor(175 * run_scale))))
local SPAWN_MAX = math.floor(num_arg("spawn_max", math.max(150, math.floor(300 * run_scale))))

local touch_enabled, button_handle = false, nil
local button_last_pressed = false
local input_sources = {}
local OUTPUT_SAMPLE_RATE = math.floor(num_arg("sample_rate_hz", 16000))
local sfx_player = nil
local sfx_ids = { jump = 1, score = 2, crash = 3 }

local function cleanup()
    if button_handle then
        pcall(button_handle.close, button_handle)
        button_handle = nil
    end
    if sfx_player then
        pcall(sfx_player.close, sfx_player)
        sfx_player = nil
    end
    if ready then
        pcall(screen.close, screen)
        ready = false
    end
end

local function load_sfx(player, kind, frequency, duration_ms)
    local bytes = math.floor(OUTPUT_SAMPLE_RATE * duration_ms / 1000) * 2
    local pcm <close> = assert(ipc.buffer(bytes))
    audio.pcm.tone(pcm, bytes, { sample_rate = OUTPUT_SAMPLE_RATE, freq_hz = frequency, gain = 0.65 })
    audio.pcm.gain(pcm, bytes, 0.85, 0.0)
    assert(player:load(sfx_ids[kind], pcm, bytes))
end

local function request_sfx(kind)
    if not sfx_player then return end
    local voice, err = sfx_player:trigger(sfx_ids[kind])
    if not voice and err and err.code ~= "timeout" then
        print("[dino] WARN: sound effect failed: " .. tostring(err.message))
    end
end

local function init_audio()
    if not audio_ok or not ipc then return end
    local ok, err = pcall(function()
        sfx_player = assert(audio.sampler({ sample_rate = OUTPUT_SAMPLE_RATE, gain = 0.85 }))
        load_sfx(sfx_player, "jump", 680, 85)
        load_sfx(sfx_player, "score", 1140, 110)
        load_sfx(sfx_player, "crash", 190, 260)
        assert(sfx_player:start())
    end)
    if not ok then
        if sfx_player then pcall(sfx_player.close, sfx_player); sfx_player = nil end
        print("[dino] WARN: audio init failed: " .. (type(err) == "table" and err.message or tostring(err)))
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

local function init_button_input(allow_fallback)
    if not ENABLE_BUTTON and not allow_fallback and BUTTON_GPIO == nil then return false end
    if not button_ok then
        print("[dino] WARN: require(button) failed")
        return false
    end

    local handle, err = button.open({
        type = "gpio",
        gpio = BUTTON_GPIO or 0,
        active_level = BUTTON_ACTIVE_LEVEL,
        long_press_ms = BUTTON_LONG_PRESS_MS,
        short_press_ms = BUTTON_SHORT_PRESS_MS,
    })
    if not handle then
        local msg = type(err) == "table" and err.message or tostring(err)
        print("[dino] WARN: button.open gpio=" .. tostring(BUTTON_GPIO or 0) .. " failed: " .. msg)
        return false
    end

    button_handle = handle
    local pressed, level_err = button_handle:is_pressed()
    if pressed == nil then
        local msg = type(level_err) == "table" and level_err.message or tostring(level_err)
        print("[dino] WARN: button:is_pressed failed: " .. msg)
        pcall(button_handle.close, button_handle)
        button_handle = nil
        return false
    end

    button_last_pressed = pressed
    add_input_source("button:gpio" .. tostring(BUTTON_GPIO or 0))
    return true
end

local function init_input()
    init_touch_input()
    if ENABLE_BUTTON or (INPUT_MODE == "auto" and not touch_enabled) then
        init_button_input(true)
    end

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

local dino_y, dino_vy, on_ground
local obs, clouds, decor, dust = {}, {}, {}, {}
local scroll_px, far_dune_px, near_dune_px, next_spawn, speed, anim_t
local score, best, state = 0, 0, "ready"
local jump_buffer_ms, shake_ms, flash_ms, over_at_ms = 0, 0, 0, 0
local last_step_phase = 0

local THEME = {
    sky = rgb(244, 241, 232),
    sky_mid = rgb(250, 236, 208),
    sky_bottom = rgb(252, 224, 182),
    sun = rgb(255, 194, 78),
    sun_center = rgb(255, 228, 152),
    cloud = rgb(255, 251, 242),
    dune_far = rgb(232, 217, 190),
    dune_near = rgb(219, 199, 162),
    sand = rgb(245, 229, 194),
    sand_mark = rgb(212, 186, 138),
    sand_edge = rgb(232, 207, 164),
    ink = rgb(35, 47, 43),
    muted = rgb(112, 119, 105),
    cactus = rgb(44, 122, 84),
    cactus_dark = rgb(29, 89, 59),
    cactus_light = rgb(88, 160, 108),
    shadow = rgb(186, 160, 118),
    card = rgb(255, 252, 244),
    accent = rgb(229, 91, 67),
    best_border = rgb(222, 213, 195),
    run_label = rgb(191, 205, 178),
    overlay_border = rgb(218, 205, 181),
    overlay_shadow = rgb(205, 190, 163),
}
local FRAME_OPTIONS = { discard = true }
local STROKE_WIDTH = 1
local STROKE_INSET = STROKE_WIDTH / 2
local sky_grad, sun_glow_grad, sun_x, sun_y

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

local CLOUD_MIN_S = math.max(5, math.floor(8 * BG_SCALE))
local CLOUD_MAX_S = math.max(CLOUD_MIN_S + 2, math.floor(13 * BG_SCALE))

local function init_decor()
    clouds, decor = {}, {}
    local cloud_lo = TOP_SAFE + 14
    local cloud_hi = math.max(cloud_lo + 8, math.floor(GY * 0.44))
    for i = 1, 4 do
        clouds[i] = {
            x = ((i - 1) * W) // 4 + rnd(0, 32),
            y = rnd(cloud_lo, cloud_hi),
            s = rnd(CLOUD_MIN_S, CLOUD_MAX_S),
            v = (16 + rnd(0, 14)) / 100,
        }
    end
    for i = 1, 8 do decor[i] = { x = rnd(0, W * 2), t = rnd(0, 2) } end
end

local function add_dust(count, burst)
    for _ = 1, count do
        dust[#dust + 1] = {
            x = DX + math.floor(DW * 0.35) + rnd(-6, 6),
            y = GY - rnd(1, 3),
            vx = burst and -rnd(12, 26) / 10 or -rnd(8, 18) / 10,
            vy = burst and -rnd(6, 16) / 10 or -rnd(2, 8) / 10,
            r = burst and rnd(2, 3) or rnd(1, 2),
            ttl = burst and 14 or 9,
        }
    end
end

local function start_jump()
    dino_vy = JUMP_V
    on_ground = false
    jump_buffer_ms = 0
    add_dust(5, true)
    request_sfx("jump")
end

local function reset(next_state)
    dino_y, dino_vy, on_ground = GY - DH, 0, true
    obs, dust = {}, {}
    scroll_px, far_dune_px, near_dune_px = 0, 0, 0
    next_spawn, speed, anim_t = 150, SCROLL_V0, 0
    score, state = 0, next_state or "ready"
    jump_buffer_ms, shake_ms, flash_ms = 0, 0, 0
    last_step_phase = 0
end

local function consume_press()
    local pressed = false
    for event in screen:events() do
        if event.type == "down" and touch_enabled then
            pressed = true
        end
    end

    if button_handle then
        local is_down, level_err = button_handle:is_pressed()
        if is_down == nil then
            local msg = type(level_err) == "table" and level_err.message or tostring(level_err)
            print("[dino] ERROR: button:is_pressed failed: " .. msg)
            return nil
        end

        pressed = pressed or (is_down and not button_last_pressed)
        button_last_pressed = is_down
    end

    return pressed
end

local function input()
    local pressed = consume_press()
    if pressed == nil then return "exit" end
    if not pressed then return end
    if state == "over" then
        if (time.millis() - over_at_ms) < 350 then return end
        reset("playing")
        start_jump()
        return
    end
    if state == "ready" then
        state = "playing"
    end
    if on_ground then
        start_jump()
    else
        -- Buffer taps just before landing so rapid jumps feel responsive.
        jump_buffer_ms = 120
    end
end

local function scaled_obs(w_lo, w_hi, h_lo, h_hi)
    local w = math.max(8, math.floor(rnd(w_lo, w_hi) * OBS_SCALE + 0.5))
    local h = clamp(math.floor(rnd(h_lo, h_hi) * OBS_SCALE + 0.5), 14, MAX_OBS_H)
    return w, h
end

local function spawn_obstacle()
    local kind = rnd(1, 3)
    if kind == 1 then
        local w, h = scaled_obs(14, 18, 28, 42)
        obs[#obs + 1] = { x = W + 6, y = GY - h, w = w, h = h, kind = "cactus", scored = false, seed = rnd(0, 6) }
    elseif kind == 2 then
        local w, h = scaled_obs(24, 34, 24, 38)
        obs[#obs + 1] = { x = W + 6, y = GY - h, w = w, h = h, kind = "cactus_pair", scored = false, seed = rnd(0, 5) }
    else
        local w, h = scaled_obs(38, 48, 20, 30)
        obs[#obs + 1] = { x = W + 6, y = GY - h, w = w, h = h, kind = "cactus_cluster", scored = false, seed = rnd(0, 5) }
    end
end

local function step(dt, df)
    local cloud_lo = TOP_SAFE + 14
    local cloud_hi = math.max(cloud_lo + 8, math.floor(GY * 0.44))
    for _, c in ipairs(clouds) do
        c.x = c.x - c.v * df
        if c.x < -c.s * 3 - 8 then
            c.x = W + rnd(8, 60)
            c.y = rnd(cloud_lo, cloud_hi)
            c.s = rnd(CLOUD_MIN_S, CLOUD_MAX_S)
        end
    end

    if shake_ms > 0 then shake_ms = math.max(0, shake_ms - dt) end
    if flash_ms > 0 then flash_ms = math.max(0, flash_ms - dt) end

    for i = #dust, 1, -1 do
        local p = dust[i]
        p.x = p.x + p.vx * df
        p.y = p.y + p.vy * df
        p.vy = p.vy + 0.05 * df
        p.ttl = p.ttl - df
        if p.ttl <= 0 then table.remove(dust, i) end
    end

    if state ~= "playing" then return end

    if jump_buffer_ms > 0 then jump_buffer_ms = math.max(0, jump_buffer_ms - dt) end
    anim_t = anim_t + df
    speed = clamp(speed + SCROLL_ACC * df, SCROLL_V0, SCROLL_MAX)
    if not on_ground then
        dino_vy = dino_vy + GRAVITY * df
        dino_y = dino_y + dino_vy * df
        if dino_y >= GY - DH then
            dino_y, dino_vy, on_ground = GY - DH, 0, true
            add_dust(4, false)
            if jump_buffer_ms > 0 then start_jump() end
        end
    else
        local step_phase = math.floor(anim_t / 4)
        if step_phase ~= last_step_phase then
            last_step_phase = step_phase
            if step_phase % 2 == 0 then add_dust(1, false) end
        end
    end

    local sv = speed * df
    scroll_px = scroll_px + sv
    far_dune_px = (far_dune_px + sv * 0.15) % W
    near_dune_px = (near_dune_px + sv * 0.35) % W
    for i = #obs, 1, -1 do
        local o = obs[i]
        o.x = o.x - sv
        if (not o.scored) and (o.x + o.w) < DX then
            o.scored = true
            score = score + 1
            if score > best then best = score end
            request_sfx("score")
        end
        if o.x + o.w < -24 then table.remove(obs, i) end
    end

    next_spawn = next_spawn - sv
    if next_spawn <= 0 then
        spawn_obstacle()
        next_spawn = rnd(SPAWN_MIN, SPAWN_MAX)
    end

    for _, d in ipairs(decor) do
        d.x = d.x - sv * 0.85
        if d.x < -12 then d.x, d.t = W + rnd(30, 200), rnd(0, 2) end
    end

    local dx1, dy1 = DX + math.floor(DW * 0.18), dino_y + math.floor(DH * 0.20)
    local dx2, dy2 = DX + DW - math.floor(DW * 0.18), dino_y + DH - math.floor(DH * 0.12)
    for i = 1, #obs do
        local o = obs[i]
        if dx1 < o.x + o.w - 2 and dx2 > o.x + 2 and dy1 < o.y + o.h and dy2 > o.y + 2 then
            state = "over"
            shake_ms = 220
            flash_ms = 140
            over_at_ms = time.millis()
            request_sfx("crash")
            break
        end
    end
end

local function draw_cloud(x, y, s)
    fc(x, y, s, THEME.cloud)
    fc(x + s, y - 3, math.floor(s * 0.82), THEME.cloud)
    fc(x + s * 2 - 2, y + 1, math.floor(s * 0.68), THEME.cloud)
    frr(x, y - math.floor(s * 0.42), s * 2, s, math.floor(s * 0.42), THEME.cloud)
end

local function draw_bg()
    if sky_grad and GY > 0 then
        fill_color = nil
        ctx.fillStyle = sky_grad
        ctx:fillRect(0, 0, W, GY)
    end
    if sun_glow_grad then
        fill_color = nil
        ctx.fillStyle = sun_glow_grad
        ctx:fillCircle(sun_x, sun_y, math.floor(44 * BG_SCALE))
    end
    fc(sun_x, sun_y, math.floor(22 * BG_SCALE), THEME.sun)
    fc(sun_x, sun_y, math.floor(15 * BG_SCALE), THEME.sun_center)

    local far_h = clamp(math.floor(H * 0.22), 36, 56)
    local near_h = clamp(math.floor(H * 0.13), 22, 34)
    local far_off = math.floor(far_dune_px)
    local near_off = math.floor(near_dune_px)
    for tile = 0, 1 do
        local ox = tile * W - far_off
        ft(ox, GY, ox + math.floor(W * 0.28), GY - far_h, ox + math.floor(W * 0.60), GY, THEME.dune_far)
        ft(ox + math.floor(W * 0.44), GY, ox + math.floor(W * 0.78), GY - far_h + 6, ox + W + 4, GY, THEME.dune_far)
    end
    for tile = 0, 1 do
        local ox = tile * W - near_off
        ft(ox, GY, ox + math.floor(W * 0.40), GY - near_h, ox + math.floor(W * 0.76), GY, THEME.dune_near)
        ft(ox + math.floor(W * 0.60), GY, ox + math.floor(W * 0.88), GY - near_h - 3, ox + W + 4, GY, THEME.dune_near)
    end

    for _, c in ipairs(clouds) do
        draw_cloud(math.floor(c.x), math.floor(c.y), c.s)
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
    local leg = (state == "ready" and 0) or (on_ground and (math.floor(anim_t / 4) % 2) or 2)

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

    -- Neck, upper snout, and lower jaw (leaving real mouth gap without overpainting sky).
    block(x, y, 28, 4, 8, 19)
    block(x, y, 31, 0, 18, 12)
    block(x, y, 34, 12, 7, 7)
    block(x, y, 34, 16, 15, 3)
    block(x, y, 40, 19, 8, 2)

    -- Dorsal back ridges, top highlight, and warm belly patch for depth.
    set_fill(PAL.dark)
    block(x, y, 25, 6, 3, 4)
    block(x, y, 21, 10, 3, 4)
    block(x, y, 15, 15, 3, 3)
    block(x, y, 3, 20, 3, 2)
    set_fill(PAL.highlight)
    block(x, y, 32, 0, 15, 2)
    block(x, y, 28, 4, 2, 10)
    set_fill(PAL.belly)
    block(x, y, 28, 19, 4, 12)
    block(x, y, 24, 24, 5, 8)

    -- Expressive eye: bright sclera + pupil while running, startled eye on crash.
    if state == "over" then
        set_fill(THEME.card)
        block(x, y, 33, 3, 5, 5)
        set_fill(THEME.accent)
        block(x, y, 35, 5, 2, 2)
    else
        set_fill(THEME.card)
        block(x, y, 34, 3, 4, 4)
        set_fill(THEME.ink)
        block(x, y, 35, 4, 2, 2)
    end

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
    local air_ratio = clamp((GY - DH - dino_y) / math.max(1, DH * 1.6), 0, 1)
    local sw = math.max(8, math.floor(DW * (0.84 - 0.36 * air_ratio)))
    fr(cx - sw // 2, GY + 3, sw, air_ratio < 0.25 and 2 or 1, THEME.shadow)
end

local function draw_dust()
    for i = 1, #dust do
        local p = dust[i]
        fc(math.floor(p.x), math.floor(p.y), p.r, THEME.sand_mark)
    end
end

local function draw_cactus_part(x, base, h, w, blossom)
    local arm_dx = math.max(3, math.floor(5 * OBS_SCALE + 0.5))
    local arm_w = math.max(3, math.floor(6 * OBS_SCALE + 0.5))
    local arm_stem = math.max(2, math.floor(3 * OBS_SCALE + 0.5))
    local arm_t = math.max(2, math.floor(4 * OBS_SCALE + 0.5))
    local arm_h1 = math.max(5, math.floor(10 * OBS_SCALE + 0.5))
    local arm_h2 = math.max(5, math.floor(9 * OBS_SCALE + 0.5))
    frr(x, base - h, w, h, 2, THEME.cactus)
    fr(x + w - 2, base - h + 2, 2, math.max(1, h - 3), THEME.cactus_dark)
    fr(x + 1, base - h + 2, math.min(2, math.max(1, w - 2)), math.max(1, h - 4), THEME.cactus_light)
    frr(x - arm_dx, base - math.floor(h * 0.58), arm_w, arm_t, 1, THEME.cactus)
    frr(x - arm_dx - arm_stem + 1, base - math.floor(h * 0.74), arm_stem, arm_h1, 1, THEME.cactus)
    frr(x + w - 1, base - math.floor(h * 0.44), arm_w, arm_t, 1, THEME.cactus)
    frr(x + w + arm_dx - arm_stem + 1, base - math.floor(h * 0.60), arm_stem, arm_h2, 1, THEME.cactus)
    if blossom then
        frr(x + 1, base - h - 2, math.max(3, w - 2), 3, 1, THEME.accent)
    end
end

local function draw_cactus(o)
    local x, y, w, h = math.floor(o.x), o.y, o.w, o.h
    local base = y + h
    local blossom = (o.seed % 3 == 0)
    local main_w = math.max(4, math.floor(7 * OBS_SCALE + 0.5))
    local stem_w = math.max(4, math.floor(6 * OBS_SCALE + 0.5))
    local thin_w = math.max(3, math.floor(5 * OBS_SCALE + 0.5))
    if o.kind == "cactus_pair" then
        draw_cactus_part(x + 2, base, h, stem_w, blossom)
        draw_cactus_part(x + w - thin_w - math.floor(4 * OBS_SCALE), base, math.max(12, h - math.floor(7 * OBS_SCALE)), thin_w, false)
    elseif o.kind == "cactus_cluster" then
        draw_cactus_part(x + math.floor(4 * OBS_SCALE), base, h, stem_w, false)
        draw_cactus_part(x + math.floor(w * 0.40), base, math.max(12, h - math.floor(8 * OBS_SCALE)), thin_w, blossom)
        draw_cactus_part(x + w - thin_w - math.floor(4 * OBS_SCALE), base, math.max(12, h - math.floor(3 * OBS_SCALE)), thin_w, false)
    else
        draw_cactus_part(x + (w - main_w) // 2, base, h, main_w, blossom)
    end
end

local function draw_obstacles()
    for i = 1, #obs do
        draw_cactus(obs[i])
    end
end

local SCORE_FONT = SCORE_FZ .. "px sans-serif"
local LABEL_FONT = LABEL_FZ .. "px sans-serif"
local TITLE_FONT = TITLE_FZ .. "px sans-serif"
local SUB_FONT = SUB_FZ .. "px sans-serif"
local hud_card_w = math.min(120, math.floor(W * 0.36))

local function draw_hud()
    local y = TOP_SAFE
    local hud_margin = W < 180 and 6 or 10
    local hud_pad = W < 180 and 5 or 10
    local span_x, span_w = frame_shape:span(y, hud_card_h)
    local lx = math.max(hud_margin, span_x + 4)
    local rx = math.min(W - hud_card_w - hud_margin, span_x + span_w - hud_card_w - 4)
    local pad_top = H < 200 and 3 or 5
    local score_y = y + pad_top + LABEL_FZ + 2

    frr(lx, y, hud_card_w, hud_card_h, 8, THEME.card)
    srr(lx, y, hud_card_w, hud_card_h, 8, THEME.best_border)
    ctx.textAlign = "left"
    ctx.font = LABEL_FONT
    set_fill(THEME.muted)
    ctx:fillText("BEST", lx + hud_pad, y + pad_top)
    ctx.font = SCORE_FONT
    set_fill(THEME.ink)
    ctx:fillText(string.format("%05d", best), lx + hud_pad, score_y)

    frr(rx, y, hud_card_w, hud_card_h, 8, THEME.ink)
    ctx.font = LABEL_FONT
    set_fill(THEME.run_label)
    ctx:fillText("RUN", rx + hud_pad, y + pad_top)
    ctx.font = SCORE_FONT
    set_fill(THEME.card)
    ctx:fillText(string.format("%05d", score), rx + hud_pad, score_y)
end

local TITLE_LINES = { "DINO DASH", "TAP OR PRESS TO JUMP" }
local over_lines = { "RUN COMPLETE", "", "TAP OR PRESS TO RETRY" }
local title_width, over_width, over_score

local function overlay_width(lines)
    local max_w = 0
    for i, text in ipairs(lines) do
        ctx.font = i == 1 and TITLE_FONT or SUB_FONT
        local tw = ctx:measureText(text).width
        max_w = math.max(max_w, tw)
    end
    local margin_x = W < 180 and 12 or 20
    local pad_x = W < 180 and 18 or 36
    return math.min(W - margin_x, math.ceil(max_w) + pad_x)
end

local function overlay_center(lines, bw)
    local title_lh = TITLE_FZ + (H < 200 and 5 or 8)
    local sub_lh = SUB_FZ + (H < 200 and 4 or 6)
    local pad_y = H < 200 and 10 or 16
    local bh = title_lh + (#lines - 1) * sub_lh + pad_y
    local bx = (W - bw) // 2
    local min_by = TOP_SAFE + hud_card_h + 4
    local by = clamp((H - bh) // 2, min_by, math.max(min_by, GY - bh - 4))
    if bw > 0 then
        frr(bx + 4, by + 5, bw, bh, 13, THEME.overlay_shadow)
        frr(bx, by, bw, bh, 13, THEME.card)
        srr(bx, by, bw, bh, 13, THEME.overlay_border)
    end
    ctx.textAlign = "center"
    local box_opts = { maxWidth = math.max(40, bw - (W < 180 and 12 or 20)), ellipsis = true }
    local line_y = by + pad_y // 2
    for i, text in ipairs(lines) do
        local is_title = i == 1
        ctx.font = is_title and TITLE_FONT or SUB_FONT
        set_fill(is_title and THEME.ink or (i == 2 and state == "over" and THEME.accent or THEME.muted))
        ctx:fillTextBox(text, bx + bw / 2, line_y, box_opts)
        line_y = line_y + (is_title and title_lh or sub_lh)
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
    ctx:save()
    if shake_ms > 0 then
        local mag = math.max(1, math.floor(4 * shake_ms / 220))
        ctx:translate(rnd(-mag, mag), rnd(-mag, mag))
    end
    draw_bg()
    draw_ground()
    draw_obstacles()
    draw_shadow(DX + DW // 2)
    draw_dust()
    draw_dino(DX, math.floor(dino_y))
    ctx:restore()

    if flash_ms > 0 then
        ctx.globalAlpha = math.min(0.45, flash_ms / 140 * 0.45)
        fr(0, 0, W, H, THEME.card)
        ctx.globalAlpha = 1
    end

    draw_hud()
    if state == "ready" then overlay_center(TITLE_LINES, title_width) end
    if state == "over" then draw_game_over() end
    screen:endFrame()
end

if not init_input() then return end
init_decor()
reset("ready")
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
    init_audio()
    local _, hud_span_w = frame_shape:span(TOP_SAFE, hud_card_h)
    local hud_pad = W < 180 and 5 or 10
    hud_card_w = math.min(math.floor((hud_span_w - 12) * 0.46), math.max(52, math.ceil(ctx:measureText("00000").width) + hud_pad * 2 + 2))
    sky_grad = ctx:createLinearGradient(0, 0, 0, math.max(1, GY))
    sky_grad:addColorStop(0, THEME.sky)
    sky_grad:addColorStop(0.65, THEME.sky_mid)
    sky_grad:addColorStop(1, THEME.sky_bottom)
    sun_x = math.min(W - math.floor(44 * BG_SCALE), safe_x + safe_w - math.floor(36 * BG_SCALE))
    sun_y = TOP_SAFE + math.floor(42 * BG_SCALE)
    sun_glow_grad = ctx:createRadialGradient(sun_x, sun_y, 0, sun_x, sun_y, math.floor(44 * BG_SCALE))
    sun_glow_grad:addColorStop(0, THEME.sun_center)
    sun_glow_grad:addColorStop(0.55, "rgba(255, 194, 78, 0.35)")
    sun_glow_grad:addColorStop(1, "rgba(255, 194, 78, 0)")
    title_width = overlay_width(TITLE_LINES)
    local t0 = time.millis()
    while true do
        if RUN_MS > 0 and (time.millis() - t0) >= RUN_MS then break end
        local started = time.millis()
        local dt = screen:beginFrame(FRAME_OPTIONS)
        local df = dt > 0 and math.min(3, dt / FRAME_MS) or 1
        if input() == "exit" then break end
        step(dt > 0 and dt or FRAME_MS, df)
        render()
        local rest = FRAME_MS - (time.millis() - started)
        time.sleep_ms(math.max(rest, 1))
    end
end, tostring)

cleanup()
if not ok2 then print("[dino] ERROR: " .. tostring(err2)) end
print("[dino] done")
