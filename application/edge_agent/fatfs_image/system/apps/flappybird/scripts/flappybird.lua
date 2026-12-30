local display = require("display")
local time = require("time")
local app_data = require("app_data")
local audio_ok, audio = pcall(require, "audio")
local ipc_ok, thread = pcall(require, "thread")
local ipc = ipc_ok and thread.ipc or nil

local button_ok, button = pcall(require, "button")
local shape_ok, display_shape = pcall(require, "display_shape")

local a = type(args) == "table" and args or {}
local function int_arg(key, default)
    local value = a[key]
    if type(value) == "number" then
        return math.floor(value)
    end
    return default
end

local function str_arg(key, default)
    local value = a[key]
    if type(value) == "string" and value ~= "" then
        return value
    end
    return default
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
local HAS_BUTTON_ARG = type(a.pin) == "number" or type(a.button_gpio) == "number"
local BUTTON_PIN = HAS_BUTTON_ARG and int_arg("pin", int_arg("button_gpio", DEFAULT_BUTTON_GPIO)) or DEFAULT_BUTTON_GPIO
local BUTTON_ACTIVE_LEVEL = int_arg("active_level", DEFAULT_BUTTON_ACTIVE_LEVEL)
local INPUT_MODE = str_arg("input_mode", HAS_BUTTON_ARG and "button" or "touch")
local FRAME_MS = 33
local RUN_TIME_MS = int_arg("run_time_ms", 0)
local OUTPUT_SAMPLE_RATE = int_arg("sample_rate_hz", 16000)

local GRAVITY = 0.82
local FLAP_VELOCITY = -7.4
local PIPE_SPEED = 3.15
local PIPE_WIDTH = 46
local PIPE_CAP_OVERHANG = 5
local PIPE_GAP = 126
local PIPE_GAP_MIN = 112
local PIPE_SPAWN_MS = 1750
local GROUND_HEIGHT = 42
local BIRD_RADIUS = 17
local BIRD_DRAW_SCALE = 0.82
local BIRD_X_RATIO = 0.26
local CLOUD_COUNT = 3
local PIPE_MARGIN = 58
local PIPE_STEP = 8
local MAX_PIPE_SHIFT = 32
local SOUND_GAIN = 0.9
local SFX_FLAP_HZ, SFX_FLAP_MS = 920, 90
local SFX_SCORE_HZ, SFX_SCORE_MS = 1320, 100
local SFX_CRASH_HZ, SFX_CRASH_MS = 180, 350
local SAVE_BEST_DELAY_MS = SFX_CRASH_MS + 150

if OUTPUT_SAMPLE_RATE <= 8000 then
    SFX_FLAP_HZ = 660
    SFX_SCORE_HZ = 880
end

local function rgb(r, g, b)
    return 0xFF000000 | (r << 16) | (g << 8) | b
end

local COLORS = {
    sky = rgb(58, 166, 232),
    sky_mid = rgb(135, 219, 250),
    sky_low = rgb(217, 246, 238),
    sun = rgb(255, 215, 115),
    sun_glow = rgb(255, 236, 175),
    cloud = rgb(247, 252, 249),
    hill_light = rgb(100, 191, 170),
    hill_dark = rgb(82, 178, 160),
    shrub = rgb(79, 163, 121),
    pipe = rgb(42, 181, 104),
    pipe_shade = rgb(23, 123, 78),
    pipe_cap = rgb(65, 211, 126),
    pipe_outline = rgb(14, 91, 68),
    pipe_highlight = rgb(122, 231, 158),
    ground = rgb(95, 188, 103),
    dirt = rgb(221, 170, 83),
    dirt_edge = rgb(238, 195, 108),
    dirt_stripe = rgb(239, 193, 99),
    accent = rgb(255, 111, 66),
    text = rgb(17, 45, 67),
    panel = rgb(251, 252, 244),
    panel_border = rgb(50, 119, 139),
    panel_shadow = rgb(40, 116, 137),
    panel_detail = rgb(76, 111, 124),
    danger = rgb(221, 70, 69),
    best_label = rgb(74, 116, 130),
    best_shadow = rgb(38, 116, 138),
    score_shadow = rgb(35, 110, 132),
    white = rgb(255, 255, 255),
}
local FRAME_OPTIONS = { discard = true }
local STROKE_WIDTH = 1
local STROKE_INSET = STROKE_WIDTH / 2
local sky_grad, sun_glow_grad, sun_x, sun_y

local input_mode = "none"
local button_handle = nil
local button_active_level = BUTTON_ACTIVE_LEVEL
local button_last_pressed = false
local sfx_player = nil
local sfx_ids = {flap = 1, score = 2, crash = 3, ready = 4}

local function load_sfx(player, kind, frequency, duration_ms, wave)
    local bytes = math.floor(OUTPUT_SAMPLE_RATE * duration_ms / 1000) * 2
    local pcm <close> = assert(ipc.buffer(bytes))
    audio.pcm.tone(pcm, bytes, {sample_rate = OUTPUT_SAMPLE_RATE, freq_hz = frequency, gain = 0.6, wave = wave})
    audio.pcm.gain(pcm, bytes, 0.85, 0.0)
    assert(player:load(sfx_ids[kind], pcm, bytes))
end

local function request_sfx(kind)
    if not sfx_player then return end
    local voice, err = sfx_player:trigger(sfx_ids[kind])
    if not voice and err and err.code ~= "timeout" then
        print("[flappybird] WARN: sound effect failed: " .. err.message)
    end
end

local BIRD_COLORS = {
    beak = rgb(244, 82, 45),
    beak_light = rgb(255, 119, 65),
    mouth = rgb(117, 27, 39),
    gold = rgb(241, 166, 4),
    yellow = rgb(255, 215, 8),
    light = rgb(255, 233, 72),
    belly = rgb(255, 241, 121),
    iris = rgb(76, 190, 218),
    pupil = rgb(28, 23, 24),
    white = rgb(250, 250, 239),
}

local BIRD_SHAPES = {
    tail_top_outer = { -26, -10, -36, -22, -31, -24, -21, -18, -14, -8, -20, -2, -34, -4 },
    tail_top_inner = { -26, -11, -34, -21, -30, -22, -21, -17, -16, -8, -21, -4, -32, -6 },
    tail_bottom_outer = { -26, 14, -36, 8, -30, 6, -16, 8, -14, 16, -22, 23, -33, 20 },
    tail_bottom_inner = { -26, 14, -34, 10, -29, 8, -18, 10, -16, 16, -23, 20, -32, 18 },
    crest = { 2, -29, -5, -30, 0, -34, 7, -32, 13, -25, 9, -21, -1, -22 },
    body_outer = { 0, 0, -24, -10, -12, -22, 8, -24, 22, -18, 28, -8, 28, 8, 18, 20, 2, 24, -16, 20, -25, 8 },
    body_inner = { 0, -2, -22, -10, -10, -20, 8, -22, 20, -16, 26, -7, 26, 6, 16, 17, 2, 21, -14, 17, -23, 6 },
    breast = { 11, 14, -5, 10, 12, 5, 26, 4, 18, 17, 3, 21, -7, 17 },
    wing_outer = { -18, 0, -25, -10, -14, -8, -6, 3, -14, 13, -25, 8 },
    wing_inner = { -19, -1, -23, -8, -15, -6, -9, 2, -15, 9, -23, 6 },
    beak_top = { 32, -4, 22, -7, 34, -8, 40, -4, 34, 1, 22, 2 },
    beak_bottom = { 31, 7, 22, 2, 34, 2, 38, 7, 32, 11, 22, 9 },
}

local data, load_err = app_data.load()
if not data then print("[flappybird] load best score: " .. load_err.message) end
local best_score = 0
if data and type(data.best_score) == "number" then
    best_score = math.max(0, math.tointeger(data.best_score) or 0)
end
local saved_best = best_score

local function save_best()
    if not data or RUN_TIME_MS > 0 or best_score <= saved_best then return end
    data.best_score = best_score
    local saved, err = app_data.save(data)
    if saved then
        saved_best = best_score
    else
        print("[flappybird] save best score: " .. err.message)
    end
end

local screen, open_err = display.open()
if not screen then
    print("[flappybird] ERROR: display init failed: " .. open_err.message)
    return
end
local screen_info = screen:info()
local ctx

local screen_created = true

local function cleanup()
    pcall(save_best)
    if button_handle then
        pcall(button_handle.close, button_handle)
        button_handle = nil
    end

    if sfx_player then
        pcall(sfx_player.close, sfx_player)
        sfx_player = nil
    end

    if screen_created then
        pcall(screen.close, screen)
        screen_created = false
    end
end

local width = screen_info.width
local height = screen_info.height

if width <= 0 or height <= 0 then
    print("[flappybird] ERROR: invalid display size after init")
    cleanup()
    return
end

local function clamp(v, min_v, max_v)
    if v < min_v then
        return min_v
    end
    if v > max_v then
        return max_v
    end
    return v
end

local frame_shape = shape_ok and display_shape.new(width, height) or {
    span = function(_, _, _) return 0, width end,
    safe_rect = function(_) return 0, 0, width, height end,
}
local safe_x, safe_y, safe_w, safe_h = frame_shape:safe_rect()

GROUND_HEIGHT = clamp(math.floor(height * 0.14), 22, 56)
local play_top = 0
local play_bottom = height - GROUND_HEIGHT
local play_height = play_bottom - play_top
local size_scale = clamp(math.min(play_height / 240, width / 240), 0.55, 1.85)
local v_scale = clamp(play_height / 240, 0.58, 2.10)
local h_scale = clamp(width / 320, 0.50, 2.20)
PIPE_WIDTH = clamp(math.floor(46 * size_scale + 0.5), 24, 68)
PIPE_CAP_OVERHANG = clamp(math.floor(5 * size_scale + 0.5), 3, 8)
BIRD_RADIUS = clamp(math.floor(17 * size_scale + 0.5), 9, 26)
BIRD_DRAW_SCALE = clamp(0.82 * size_scale, 0.45, 1.30)
GRAVITY = 0.82 * v_scale
FLAP_VELOCITY = -7.4 * v_scale
PIPE_SPEED = 3.15 * h_scale
PIPE_GAP = clamp(math.floor(play_height * 0.44), math.max(56, BIRD_RADIUS * 5), math.floor(play_height * 0.52))
PIPE_GAP_MIN = math.max(math.max(48, BIRD_RADIUS * 4), PIPE_GAP - clamp(math.floor(play_height * 0.08), 10, 24))
PIPE_MARGIN = clamp(math.floor(play_height * 0.12), 14, 64)
MAX_PIPE_SHIFT = clamp(math.floor(play_height * 0.16), 20, 80)

local bird_x = math.max(safe_x + BIRD_RADIUS + 10, math.floor(width * BIRD_X_RATIO))
local score = 0
local frame_count = 0
local state = "title"
local bird_y = math.floor(play_bottom * 0.80)
local bird_vy = 0
local bird_angle = 0
local spawn_timer_ms = 0
local world_scroll = 0
local crash_flash_ms = 0
local shake_ms = 0
local score_pop_ms = 0
local crashed_at_ms = 0
local crash_save_done = false
local pipes = {}
local cloud_offsets = {}
local particles = {}
local last_gap_top = nil

math.randomseed((math.floor(time.millis()) + width * 13 + height * 17) & 0x7fffffff)

for i = 1, CLOUD_COUNT do
    local cloud_base = math.max(6, math.floor(9 * size_scale))
    cloud_offsets[i] = {
        x = ((i - 1) * width) // CLOUD_COUNT + math.random(0, 24),
        y = math.max(24, safe_y + math.floor(24 * size_scale)) + math.random(0, math.max(10, math.floor(play_height * 0.20))),
        size = cloud_base + math.random(0, math.max(4, math.floor(7 * size_scale))),
        speed = 0.18 + math.random() * 0.24,
    }
end

local function snap_step(v, step)
    return (v // step) * step
end

local function new_pipe(x)
    local gap = math.max(PIPE_GAP_MIN, PIPE_GAP - math.min(score, PIPE_GAP - PIPE_GAP_MIN))
    local min_gap_top = PIPE_MARGIN
    local max_gap_top = math.max(min_gap_top, play_bottom - gap - PIPE_MARGIN)
    local base_gap_top

    if last_gap_top == nil then
        local range = math.max(0, max_gap_top - min_gap_top)
        base_gap_top = min_gap_top + math.random(0, range)
    else
        local shift = math.random(-MAX_PIPE_SHIFT, MAX_PIPE_SHIFT)
        base_gap_top = last_gap_top + shift
    end

    local gap_top = clamp(base_gap_top, min_gap_top, max_gap_top)
    gap_top = snap_step(gap_top, PIPE_STEP)
    gap_top = clamp(gap_top, min_gap_top, max_gap_top)
    last_gap_top = gap_top

    return {
        x = x,
        gap_top = gap_top,
        gap_bottom = gap_top + gap,
        scored = false,
    }
end

local function reset_round(next_state)
    score = 0
    state = next_state or "title"
    bird_y = math.floor(play_bottom * (state == "title" and 0.80 or 0.50))
    bird_vy = 0
    bird_angle = 0
    spawn_timer_ms = 0
    crash_flash_ms = 0
    shake_ms = 0
    score_pop_ms = 0
    crash_save_done = false
    last_gap_top = nil
    particles = {}
    pipes = { new_pipe(state == "title" and width - PIPE_WIDTH - 18 or width + 84) }
end

local function add_particles(count, burst)
    for _ = 1, count do
        particles[#particles + 1] = {
            x = bird_x - 24 + math.random(-3, 4),
            y = bird_y + math.random(-7, 7),
            vx = burst and math.random(-18, 14) / 10 or math.random(-18, -8) / 10,
            vy = burst and math.random(-18, 18) / 10 or math.random(-8, 8) / 10,
            radius = math.random(2, 4),
            ttl = burst and 16 or 10,
            color = math.random(0, 1) == 0 and BIRD_COLORS.gold or BIRD_COLORS.light,
        }
    end
end

local function flap()
    bird_vy = FLAP_VELOCITY
    bird_angle = -0.42
    add_particles(4, false)
    request_sfx("flap")
end

local function update_particles(df)
    for i = #particles, 1, -1 do
        local particle = particles[i]
        particle.x = particle.x + particle.vx * df
        particle.y = particle.y + particle.vy * df
        particle.vy = particle.vy + 0.08 * df
        particle.ttl = particle.ttl - df
        if particle.ttl <= 0 then
            table.remove(particles, i)
        end
    end
end

local function draw_cloud(x, y, size)
    ctx:fillCircle(x, y, size)
    ctx:fillCircle(x + size, y - 3, math.floor(size * 0.82))
    ctx:fillCircle(x + size * 2 - 3, y + 1, math.floor(size * 0.66))
    ctx:fillRoundRect(x, y - math.floor(size * 0.45), size * 2, size, math.floor(size * 0.45))
end

local function draw_background()
    if sky_grad and play_bottom > 0 then
        ctx.fillStyle = sky_grad
        ctx:fillRect(0, 0, width, play_bottom)
    end
    if sun_glow_grad then
        ctx.fillStyle = sun_glow_grad
        ctx:fillCircle(sun_x, sun_y, math.floor(42 * size_scale))
    end
    ctx.fillStyle = COLORS.sun_glow
    ctx:fillCircle(sun_x, sun_y, math.floor(24 * size_scale))
    ctx.fillStyle = COLORS.sun
    ctx:fillCircle(sun_x, sun_y, math.floor(17 * size_scale))

    ctx.fillStyle = COLORS.cloud
    for i = 1, CLOUD_COUNT do
        local cloud = cloud_offsets[i]
        local drift = math.floor((world_scroll * 0.12 * cloud.speed + cloud.x) % (width + 64)) - 32
        draw_cloud(drift, cloud.y, cloud.size)
    end

    local horizon = play_bottom - clamp(math.floor(play_height * 0.24), 40, 60)
    local hill_off = math.floor(world_scroll * 0.2) % width
    for tile = 0, 1 do
        local ox = tile * width - hill_off
        ctx.fillStyle = COLORS.hill_light
        ctx:fillTriangle(ox, play_bottom, ox + math.floor(width * 0.18), horizon + 8, ox + math.floor(width * 0.44), play_bottom)
        ctx.fillStyle = COLORS.hill_dark
        ctx:fillTriangle(ox + math.floor(width * 0.26), play_bottom, ox + math.floor(width * 0.54), horizon - 10, ox + math.floor(width * 0.84), play_bottom)
        ctx.fillStyle = COLORS.hill_light
        ctx:fillTriangle(ox + math.floor(width * 0.66), play_bottom, ox + math.floor(width * 0.88), horizon + 10, ox + width + 2, play_bottom)
    end

    local shrub_off = math.floor(world_scroll * 0.45) % width
    ctx.fillStyle = COLORS.shrub
    for tile = 0, 1 do
        local ox = tile * width - shrub_off
        ctx:fillCircle(ox + math.floor(width * 0.12), play_bottom - 14, 22)
        ctx:fillCircle(ox + math.floor(width * 0.26), play_bottom - 10, 18)
        ctx:fillCircle(ox + math.floor(width * 0.78), play_bottom - 13, 24)
    end

    ctx.fillStyle = COLORS.ground
    ctx:fillRect(0, play_bottom, width, GROUND_HEIGHT)
    ctx.fillStyle = COLORS.dirt
    ctx:fillRect(0, play_bottom + 10, width, GROUND_HEIGHT - 10)
    ctx.fillStyle = COLORS.dirt_edge
    ctx:fillRect(0, play_bottom + 10, width, 4)

    local stripe_w = 18
    local offset = math.floor(world_scroll) % (stripe_w * 2)
    ctx.fillStyle = COLORS.dirt_stripe
    for x = -stripe_w, width + stripe_w, stripe_w * 2 do
        ctx:fillRoundRect(x - offset, play_bottom + 21, stripe_w, 5, 2)
    end
end

local function draw_pipe(pipe)
    local x = math.floor(pipe.x)
    local top_h = pipe.gap_top
    local bottom_y = pipe.gap_bottom
    local bottom_h = play_bottom - bottom_y
    local cap_x = x - PIPE_CAP_OVERHANG
    local cap_w = PIPE_WIDTH + PIPE_CAP_OVERHANG * 2
    local cap_h = clamp(math.floor(16 * size_scale + 0.5), 10, 22)
    local cap_inner_h = cap_h - 4
    local shade_w = clamp(math.floor(7 * size_scale + 0.5), 4, 10)
    local hi_w = clamp(math.floor(5 * size_scale + 0.5), 3, 7)
    local hi_x = x + math.max(3, math.floor(6 * size_scale + 0.5))
    local neck_off = cap_h + 3

    ctx.fillStyle = COLORS.pipe_outline
    if top_h + 8 > 0 then ctx:fillRoundRect(x, -8, PIPE_WIDTH, top_h + 8, 8) end
    ctx.fillStyle = COLORS.pipe
    if top_h + 6 > 0 then ctx:fillRoundRect(x + 2, -8, PIPE_WIDTH - 4, top_h + 6, 6) end
    ctx.fillStyle = COLORS.pipe_shade
    ctx:fillRect(x + PIPE_WIDTH - shade_w - 2, 0, shade_w, math.max(0, top_h - 10))
    ctx.fillStyle = COLORS.pipe_highlight
    ctx:fillRoundRect(hi_x, 0, hi_w, math.max(0, top_h - cap_h - 2), 2)
    if top_h > neck_off then
        ctx.fillStyle = COLORS.pipe_shade
        ctx:fillRect(x + 2, top_h - neck_off, PIPE_WIDTH - 4, 3)
    end
    ctx.fillStyle = COLORS.pipe_outline
    ctx:fillRoundRect(cap_x, top_h - cap_h, cap_w, cap_h, 6)
    ctx.fillStyle = COLORS.pipe_cap
    ctx:fillRoundRect(cap_x + 2, top_h - cap_h + 2, cap_w - 4, cap_inner_h, 4)

    ctx.fillStyle = COLORS.pipe_outline
    if bottom_h + 8 > 0 then ctx:fillRoundRect(x, bottom_y, PIPE_WIDTH, bottom_h + 8, 8) end
    ctx.fillStyle = COLORS.pipe
    if bottom_h + 6 > 0 then ctx:fillRoundRect(x + 2, bottom_y + 2, PIPE_WIDTH - 4, bottom_h + 6, 6) end
    ctx.fillStyle = COLORS.pipe_shade
    ctx:fillRect(x + PIPE_WIDTH - shade_w - 2, bottom_y + 10, shade_w, math.max(0, bottom_h - 10))
    ctx.fillStyle = COLORS.pipe_highlight
    ctx:fillRoundRect(hi_x, bottom_y + cap_h + 2, hi_w, math.max(0, bottom_h - cap_h - 2), 2)
    if bottom_h > neck_off then
        ctx.fillStyle = COLORS.pipe_shade
        ctx:fillRect(x + 2, bottom_y + cap_h, PIPE_WIDTH - 4, 3)
    end
    ctx.fillStyle = COLORS.pipe_outline
    ctx:fillRoundRect(cap_x, bottom_y, cap_w, cap_h, 6)
    ctx.fillStyle = COLORS.pipe_cap
    ctx:fillRoundRect(cap_x + 2, bottom_y + 2, cap_w - 4, cap_inner_h, 4)
end

local function bird_scale(value)
    if value >= 0 then
        return math.floor(value * BIRD_DRAW_SCALE + 0.5)
    end
    return math.ceil(value * BIRD_DRAW_SCALE - 0.5)
end

-- Each shape is a fan center followed by its outline; one polygon fill avoids seams between fan triangles.
local function bird_polygon(shape, shift)
    local points = {}
    for i = 3, #shape, 2 do
        points[#points + 1] = shape[i] * BIRD_DRAW_SCALE
        points[#points + 1] = (shape[i + 1] + shift) * BIRD_DRAW_SCALE
    end
    return points
end

local WING_UP_SHIFT, WING_DOWN_SHIFT = -3, 3
local bird_polygons = {}
for name, shape in pairs(BIRD_SHAPES) do
    if name == "wing_outer" or name == "wing_inner" then
        bird_polygons[name] = {
            [WING_UP_SHIFT] = bird_polygon(shape, WING_UP_SHIFT),
            [WING_DOWN_SHIFT] = bird_polygon(shape, WING_DOWN_SHIFT),
        }
    else
        bird_polygons[name] = bird_polygon(shape, 0)
    end
end

local function draw_bird()
    local c, p = BIRD_COLORS, bird_polygons
    local wing_up = state ~= "crashed" and (((frame_count // 3) % 4) < 2)
    local wing_shift = wing_up and WING_UP_SHIFT or WING_DOWN_SHIFT
    local bob = state == "title" and math.floor(math.sin(frame_count * 0.14) * 4) or 0
    local angle = state == "title" and math.sin(frame_count * 0.14) * 0.08 or bird_angle

    ctx:save()
    ctx:translate(bird_x, math.floor(bird_y) + bob)
    ctx:rotate(angle)

    ctx.fillStyle = c.gold
    ctx:fillPolygon(p.tail_top_outer)
    ctx:fillCircle(bird_scale(-31), bird_scale(-15), bird_scale(8))
    ctx.fillStyle = c.light
    ctx:fillPolygon(p.tail_top_inner)
    ctx:fillCircle(bird_scale(-30), bird_scale(-15), bird_scale(6))
    ctx.fillStyle = c.gold
    ctx:fillPolygon(p.tail_bottom_outer)
    ctx:fillCircle(bird_scale(-31), bird_scale(14), bird_scale(6))
    ctx.fillStyle = c.yellow
    ctx:fillPolygon(p.tail_bottom_inner)
    ctx:fillCircle(bird_scale(-30), bird_scale(14), bird_scale(4))

    ctx.fillStyle = c.gold
    ctx:fillPolygon(p.crest)
    ctx:fillCircle(bird_scale(0), bird_scale(-32), bird_scale(3))
    ctx.fillStyle = c.light
    ctx:fillTriangle(bird_scale(-2), bird_scale(-29), bird_scale(1), bird_scale(-33), bird_scale(11), bird_scale(-23))

    ctx.fillStyle = c.gold
    ctx:fillPolygon(p.body_outer)
    ctx.fillStyle = c.yellow
    ctx:fillPolygon(p.body_inner)
    ctx.fillStyle = c.gold
    ctx:fillCircle(bird_scale(12), bird_scale(-8), bird_scale(16))
    ctx.fillStyle = c.yellow
    ctx:fillCircle(bird_scale(12), bird_scale(-9), bird_scale(14))
    ctx.fillStyle = c.belly
    ctx:fillPolygon(p.breast)

    ctx.fillStyle = c.gold
    ctx:fillPolygon(p.wing_outer[wing_shift])
    ctx:fillCircle(bird_scale(-20), bird_scale(-1 + wing_shift), bird_scale(8))
    ctx.fillStyle = c.light
    ctx:fillPolygon(p.wing_inner[wing_shift])
    ctx:fillCircle(bird_scale(-19), bird_scale(-2 + wing_shift), bird_scale(5))
    ctx.strokeStyle = c.gold
    ctx:line(bird_scale(-22) + 0.5, bird_scale(4 + wing_shift) + 0.5, bird_scale(-12) + 0.5, bird_scale(8 + wing_shift) + 0.5)
    ctx:line(bird_scale(-20) + 0.5, bird_scale(8 + wing_shift) + 0.5, bird_scale(-13) + 0.5, bird_scale(10 + wing_shift) + 0.5)

    ctx.fillStyle = c.beak_light
    ctx:fillPolygon(p.beak_top)
    ctx.fillStyle = c.beak
    ctx:fillPolygon(p.beak_bottom)
    ctx.fillStyle = c.mouth
    ctx:fillTriangle(bird_scale(22), bird_scale(1), bird_scale(35), bird_scale(2), bird_scale(22), bird_scale(5))

    ctx.fillStyle = c.white
    ctx:fillRoundRect(bird_scale(10), bird_scale(-18), bird_scale(14), bird_scale(20), bird_scale(7))
    if state == "crashed" then
        ctx.strokeStyle = c.pupil
        ctx.lineWidth = 2
        ctx:line(bird_scale(14), bird_scale(-12), bird_scale(22), bird_scale(-4))
        ctx:line(bird_scale(22), bird_scale(-12), bird_scale(14), bird_scale(-4))
        ctx.lineWidth = STROKE_WIDTH
    else
        ctx.fillStyle = c.iris
        ctx:fillRoundRect(bird_scale(18), bird_scale(-14), bird_scale(6), bird_scale(14), bird_scale(3))
        ctx.fillStyle = c.pupil
        ctx:fillRoundRect(bird_scale(21), bird_scale(-10), bird_scale(5), bird_scale(9), bird_scale(2))
        ctx.fillStyle = c.white
        ctx:fillRect(bird_scale(21), bird_scale(-11), bird_scale(3), bird_scale(3))
    end

    ctx:restore()
end

local function draw_particles()
    local color
    for i = 1, #particles do
        local particle = particles[i]
        if particle.color ~= color then
            color = particle.color
            ctx.fillStyle = color
        end
        ctx:fillCircle(math.floor(particle.x), math.floor(particle.y), particle.radius)
    end
end

local function draw_scoreboard()
    local narrow = width < 180
    local pill_h = narrow and 24 or 30
    local pill_pad = narrow and 6 or 10
    ctx.font = (narrow and 12 or 15) .. "px sans-serif"
    local best_str = tostring(best_score)
    local pill_w = math.max(narrow and 58 or 70, (narrow and 38 or 50) + math.ceil(ctx:measureText(best_str).width))
    local pill_y = math.max(narrow and 6 or 8, safe_y + 4)
    local span_x, span_w = frame_shape:span(pill_y, pill_h)
    local pill_x = math.min(width - pill_w - pill_pad, span_x + span_w - pill_w - 4)
    local cy = pill_y + pill_h / 2
    ctx.fillStyle = COLORS.best_shadow
    ctx:fillRoundRect(pill_x + 2, pill_y + 2, pill_w, pill_h, 9)
    ctx.fillStyle = COLORS.panel
    ctx:fillRoundRect(pill_x, pill_y, pill_w, pill_h, 9)
    ctx.textAlign = "left"
    ctx.textBaseline = "middle"
    ctx.font = (narrow and 8 or 9) .. "px sans-serif"
    ctx.fillStyle = COLORS.best_label
    ctx:fillText("BEST", pill_x + (narrow and 6 or 8), cy)
    ctx.font = (narrow and 12 or 15) .. "px sans-serif"
    ctx.fillStyle = COLORS.text
    ctx:fillText(best_str, pill_x + (narrow and 32 or 43), cy)

    if state == "playing" then
        local score_text = tostring(score)
        local compact_score = narrow or play_height < 160
        local score_px = compact_score and (score_pop_ms > 0 and 28 or 24) or (score_pop_ms > 0 and 40 or 34)
        local score_y = narrow and (pill_y + pill_h + 2) or pill_y
        ctx.textAlign = "center"
        ctx.textBaseline = "top"
        ctx.font = score_px .. "px sans-serif"
        ctx.fillStyle = COLORS.score_shadow
        ctx:fillText(score_text, width / 2 + 2, score_y + 2)
        ctx.fillStyle = COLORS.white
        ctx:fillText(score_text, width / 2, score_y)
    end
end

local PANEL_WIDTH = clamp(safe_w - (width < 180 and 12 or 24), math.min(116, width - 12), 320)
local TITLE_BOX = { maxWidth = math.max(60, PANEL_WIDTH - (width < 180 and 14 or 28)) }
local DETAIL_BOX = { maxWidth = math.max(60, PANEL_WIDTH - (width < 180 and 16 or 32)), ellipsis = true }

local function draw_center_panel(title, detail, action, accent_color)
    local narrow = width < 180
    local xshort = play_height < 160
    local compact_panel = play_height < 220 or narrow
    local panel_w = PANEL_WIDTH
    local panel_h = xshort and 84 or (compact_panel and 100 or 116)
    local panel_x = (width - panel_w) // 2
    local min_py = math.max(4, safe_y + 2)
    local max_py = math.max(min_py, play_bottom - panel_h - (state == "title" and not xshort and 24 or 4))
    local raw_py = state == "title" and math.floor((play_bottom - panel_h) * 0.16) or math.floor((play_bottom - panel_h) * 0.42)
    local panel_y = clamp(raw_py, min_py, max_py)

    ctx.fillStyle = COLORS.panel_shadow
    if panel_w > 0 then ctx:fillRoundRect(panel_x + 5, panel_y + 6, panel_w, panel_h, 16) end
    ctx.fillStyle = COLORS.panel
    if panel_w > 0 then
        ctx:fillRoundRect(panel_x, panel_y, panel_w, panel_h, 16)
        ctx.strokeStyle = COLORS.panel_border
        ctx:strokeRoundRect(panel_x + STROKE_INSET, panel_y + STROKE_INSET,
            panel_w - STROKE_WIDTH, panel_h - STROKE_WIDTH, 16 - STROKE_INSET)
    end
    ctx.fillStyle = accent_color
    ctx:fillRoundRect(panel_x + (narrow and 10 or 16), panel_y + (xshort and 7 or compact_panel and 10 or 13), narrow and 32 or 46, xshort and 4 or 5, 3)
    local center_x = panel_x + panel_w / 2
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx.font = (xshort and 16 or (narrow or compact_panel) and 19 or 24) .. "px sans-serif"
    ctx.fillStyle = COLORS.text
    ctx:fillTextBox(title, center_x, panel_y + (xshort and 22 or compact_panel and 30 or 37), TITLE_BOX)
    ctx.font = (narrow and 10 or 12) .. "px sans-serif"
    ctx.fillStyle = COLORS.panel_detail
    ctx:fillTextBox(detail, center_x, panel_y + (xshort and 39 or compact_panel and 50 or 61), DETAIL_BOX)

    local button_w = math.min(170, panel_w - (narrow and 20 or 48))
    local button_x = panel_x + (panel_w - button_w) // 2
    local button_y = panel_y + (xshort and 54 or compact_panel and 65 or 79)
    local button_h = xshort and 22 or compact_panel and 25 or 27
    ctx.fillStyle = accent_color
    if button_w > 0 then ctx:fillRoundRect(button_x, button_y, button_w, button_h, 10) end
    ctx.font = (narrow and 11 or 13) .. "px sans-serif"
    ctx.fillStyle = COLORS.white
    ctx:fillText(action, center_x, button_y + button_h / 2)
end

local function action_label(verb)
    if input_mode == "display_touch" then
        return "TAP TO " .. string.upper(verb)
    end
    if input_mode == "button" then
        return "PRESS TO " .. string.upper(verb)
    end
    return string.upper(verb)
end

local function render()
    ctx:save()
    if shake_ms > 0 then
        local mag = math.max(1, math.floor(3 * shake_ms / 220))
        ctx:translate(math.random(-mag, mag), math.random(-mag, mag))
    end
    draw_background()

    for i = 1, #pipes do
        draw_pipe(pipes[i])
    end

    draw_particles()
    draw_bird()
    ctx:restore()

    if crash_flash_ms > 0 then
        ctx.globalAlpha = math.min(0.45, crash_flash_ms / 180 * 0.45)
        ctx.fillStyle = COLORS.white
        ctx:fillRect(0, 0, width, height)
        ctx.globalAlpha = 1
    end

    draw_scoreboard()

    if state == "title" then
        draw_center_panel("FLAPPY FLIGHT", "THREAD THE GATES", action_label("fly"), COLORS.accent)
    elseif state == "crashed" then
        draw_center_panel("ROUND OVER", "SCORE " .. tostring(score) .. "  /  BEST " .. tostring(best_score), action_label("retry"), COLORS.danger)
    end

    screen:endFrame()
end

local function circle_rect_hit(cx, cy, radius, rx, ry, rw, rh)
    local nearest_x = math.max(rx, math.min(cx, rx + rw))
    local nearest_y = math.max(ry, math.min(cy, ry + rh))
    local dx = cx - nearest_x
    local dy = cy - nearest_y
    return dx * dx + dy * dy <= radius * radius
end

local function set_crashed()
    if state == "crashed" then
        return
    end
    crash_flash_ms = 180
    shake_ms = 220
    crashed_at_ms = time.millis()
    crash_save_done = false
    add_particles(10, true)
    request_sfx("crash")
    state = "crashed"
end

local function update_playing(dt, df)
    bird_vy = bird_vy + GRAVITY * df
    bird_y = bird_y + bird_vy * df
    if bird_vy > 1.5 then
        bird_angle = math.min(1.05, bird_angle + 0.065 * df)
    elseif bird_vy < 0 then
        bird_angle = math.max(-0.42, bird_angle - 0.04 * df)
    end
    spawn_timer_ms = spawn_timer_ms + (dt > 0 and dt or FRAME_MS)

    if spawn_timer_ms >= PIPE_SPAWN_MS then
        spawn_timer_ms = spawn_timer_ms - PIPE_SPAWN_MS
        pipes[#pipes + 1] = new_pipe(width + PIPE_WIDTH + 8)
    end

    local speed_step = (PIPE_SPEED + math.min(score * 0.04, 1.0)) * df
    world_scroll = world_scroll + speed_step
    for i = #pipes, 1, -1 do
        local pipe = pipes[i]
        pipe.x = pipe.x - speed_step

        if not pipe.scored and pipe.x + PIPE_WIDTH < bird_x then
            pipe.scored = true
            score = score + 1
            score_pop_ms = 180
            if score > best_score then
                best_score = score
            end
            request_sfx("score")
        end

        if pipe.x + PIPE_WIDTH < -4 then
            table.remove(pipes, i)
        elseif circle_rect_hit(bird_x + 3, bird_y, BIRD_RADIUS, pipe.x - PIPE_CAP_OVERHANG, 0, PIPE_WIDTH + PIPE_CAP_OVERHANG * 2, pipe.gap_top)
            or circle_rect_hit(bird_x + 3, bird_y, BIRD_RADIUS, pipe.x - PIPE_CAP_OVERHANG, pipe.gap_bottom, PIPE_WIDTH + PIPE_CAP_OVERHANG * 2, play_bottom - pipe.gap_bottom) then
            set_crashed()
        end
    end

    if bird_y - BIRD_RADIUS <= play_top or bird_y + BIRD_RADIUS >= play_bottom then
        set_crashed()
    end
end

local function init_input()
    if INPUT_MODE ~= "button" and screen_info.touch then
        input_mode = "display_touch"
        return true
    end

    if not button_ok then
        print("[flappybird] ERROR: require(button) failed")
        return false
    end

    local button_err
    button_handle, button_err = button.open({
        type = "gpio",
        gpio = BUTTON_PIN,
        active_level = button_active_level,
    })
    if not button_handle then
        local msg = type(button_err) == "table" and button_err.message or tostring(button_err)
        print("[flappybird] ERROR: button.open failed on gpio " .. tostring(BUTTON_PIN) .. ": " .. msg)
        return false
    end

    local pressed, level_err = button_handle:is_pressed()
    if pressed == nil then
        local msg = type(level_err) == "table" and level_err.message or tostring(level_err)
        print("[flappybird] ERROR: button:is_pressed failed: " .. msg)
        cleanup()
        return false
    end
    button_last_pressed = pressed

    input_mode = "button"
    return true
end

local function consume_input_tap()
    local touched = false
    for event in screen:events() do
        touched = touched or event.type == "down"
    end
    if input_mode == "display_touch" then
        return touched
    end

    if input_mode == "button" then
        local pressed, level_err = button_handle:is_pressed()
        if pressed == nil then
            local msg = type(level_err) == "table" and level_err.message or tostring(level_err)
            print("[flappybird] ERROR: button:is_pressed failed: " .. msg)
            return nil
        end

        local tapped = pressed and not button_last_pressed
        button_last_pressed = pressed
        return tapped
    end

    return false
end

local function init_audio()
    if not audio_ok or not ipc then
        print("[flappybird] WARN: audio modules unavailable")
        return
    end
    local ok, err = pcall(function()
        sfx_player = assert(audio.sampler({sample_rate = OUTPUT_SAMPLE_RATE, gain = SOUND_GAIN}))
        load_sfx(sfx_player, "flap", SFX_FLAP_HZ, SFX_FLAP_MS)
        load_sfx(sfx_player, "score", SFX_SCORE_HZ, SFX_SCORE_MS)
        -- Use a square wave so odd harmonics stay audible on small speakers at 180 Hz.
        load_sfx(sfx_player, "crash", SFX_CRASH_HZ, SFX_CRASH_MS, "square")
        load_sfx(sfx_player, "ready", 660, 120)
        assert(sfx_player:start())
    end)
    if not ok then
        if sfx_player then sfx_player:close(); sfx_player = nil end
        print("[flappybird] WARN: audio init failed: " .. (type(err) == "table" and err.message or tostring(err)))
        return
    end
    request_sfx("ready")
end

local run_ok, run_err = xpcall(function()
    if not init_input() then
        return
    end

    ctx = screen:getContext("2d")
    ctx.lineWidth = STROKE_WIDTH
    sky_grad = ctx:createLinearGradient(0, 0, 0, math.max(1, play_bottom))
    sky_grad:addColorStop(0, COLORS.sky)
    sky_grad:addColorStop(0.62, COLORS.sky_mid)
    sky_grad:addColorStop(1, COLORS.sky_low)
    sun_x = math.min(width - math.floor(46 * size_scale), safe_x + safe_w - math.floor(36 * size_scale))
    sun_y = math.max(math.floor(36 * size_scale), safe_y + math.floor(32 * size_scale))
    sun_glow_grad = ctx:createRadialGradient(sun_x, sun_y, 0, sun_x, sun_y, math.floor(42 * size_scale))
    sun_glow_grad:addColorStop(0, COLORS.sun_glow)
    sun_glow_grad:addColorStop(0.55, "rgba(255, 236, 175, 0.38)")
    sun_glow_grad:addColorStop(1, "rgba(255, 236, 175, 0)")
    init_audio()
    reset_round("title")

    print(string.format("[flappybird] ready screen=%dx%d run_ms=%d", width, height, RUN_TIME_MS))
    if input_mode == "display_touch" then
        print("[flappybird] display touch ready, tap anywhere to flap, tap after crashing to restart")
    else
        print(string.format("[flappybird] button gpio=%d active_level=%d", BUTTON_PIN, button_active_level))
    end

    -- Advance physics from frame dt so speed stays consistent across panel refresh rates.
    local started_at = time.millis()
    while true do
        if RUN_TIME_MS > 0 and (time.millis() - started_at) >= RUN_TIME_MS then
            break
        end
        local frame_started = time.millis()
        local dt = screen:beginFrame(FRAME_OPTIONS)
        local step_ms = dt > 0 and dt or FRAME_MS
        local df = math.min(3, step_ms / FRAME_MS)

        if crash_flash_ms > 0 then crash_flash_ms = math.max(0, crash_flash_ms - step_ms) end
        if shake_ms > 0 then shake_ms = math.max(0, shake_ms - step_ms) end
        if score_pop_ms > 0 then score_pop_ms = math.max(0, score_pop_ms - step_ms) end

        local tapped = consume_input_tap()
        if tapped == nil then
            screen:endFrame()
            break
        end

        if tapped then
            if state == "title" then
                reset_round("playing")
                flap()
            elseif state == "playing" then
                flap()
            elseif state == "crashed" and (time.millis() - crashed_at_ms) >= 350 then
                reset_round("playing")
                flap()
            end
        end

        local was_playing = state == "playing"
        if was_playing then
            update_playing(step_ms, df)
        elseif state == "title" then
            world_scroll = world_scroll + 0.6 * df
        end

        update_particles(df)
        render()
        -- Keep synchronous storage out of gameplay, the open display frame, and the active crash sound.
        if state == "crashed" and not crash_save_done and best_score > saved_best and (time.millis() - crashed_at_ms) >= SAVE_BEST_DELAY_MS then
            crash_save_done = true
            save_best()
        end
        frame_count = frame_count + 1
        local rest = FRAME_MS - (time.millis() - frame_started)
        -- Let idle and lower-priority work run even when rendering misses its frame budget.
        time.sleep_ms(math.max(rest, 1))
    end
end, tostring)

cleanup()
if not run_ok then
    print("[flappybird] ERROR: " .. tostring(run_err))
end
print("[flappybird] done")
