local display = require("display")
local time = require("time")
local audio_ok, audio = pcall(require, "audio")

local button_ok, button = pcall(require, "button")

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

local BUTTON_PIN = int_arg("pin", int_arg("button_gpio", 0))
local BUTTON_ACTIVE_LEVEL = int_arg("active_level", 0)
local HAS_BUTTON_ARG = type(a.pin) == "number" or type(a.button_gpio) == "number"
local INPUT_MODE = str_arg("input_mode", HAS_BUTTON_ARG and "button" or "touch")
local FRAME_MS = 33
local RUN_TIME_MS = int_arg("run_time_ms", 180000)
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
local SOUND_VOLUME = 90
local UAC_FLUSH_PCM_BYTES = 4000 -- min PCM bytes for UAC host write
local SFX_FLAP_HZ, SFX_FLAP_MS = 920, 90
local SFX_SCORE_HZ, SFX_SCORE_MS = 1320, 100
local SFX_CRASH_HZ, SFX_CRASH_MS = 180, 350

if OUTPUT_SAMPLE_RATE <= 8000 then
    SFX_FLAP_HZ = 660
    SFX_SCORE_HZ = 880
end

local function rgb(r, g, b)
    return 0xFF000000 | (r << 16) | (g << 8) | b
end

local COLORS = {
    sky = rgb(102, 205, 237),
    sky_low = rgb(147, 224, 223),
    sun = rgb(255, 215, 115),
    sun_glow = rgb(255, 231, 155),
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
local FRAME_OPTIONS = { clear = COLORS.sky }
local STROKE_WIDTH = 1
local STROKE_INSET = STROKE_WIDTH / 2

local input_mode = "none"
local button_handle = nil
local button_active_level = BUTTON_ACTIVE_LEVEL
local button_last_level = 1
local audio_output = nil
local sfx_cache = {}
local sfx_pending = nil

local function build_tone_pcm(freq_hz, duration_ms)
    local rate = OUTPUT_SAMPLE_RATE
    local frames = math.floor(rate * duration_ms / 1000)
    if frames <= 0 then
        return string.rep("\0", UAC_FLUSH_PCM_BYTES)
    end

    local amp = 18000
    local phase = 0
    local step = 2 * math.pi * freq_hz / rate
    local chunks = {}
    for i = 1, frames do
        local s = math.floor(math.sin(phase) * amp + 0.5)
        phase = phase + step
        if s > 32767 then
            s = 32767
        elseif s < -32768 then
            s = -32768
        end
        local u = s < 0 and (s + 65536) or s
        chunks[i] = string.char(u % 256, math.floor(u / 256) % 256)
    end

    local pcm = table.concat(chunks)
    if #pcm < UAC_FLUSH_PCM_BYTES then
        pcm = pcm .. string.rep("\0", UAC_FLUSH_PCM_BYTES - #pcm)
    end
    return pcm
end

local function init_sfx_cache()
    sfx_cache.flap = build_tone_pcm(SFX_FLAP_HZ, SFX_FLAP_MS)
    sfx_cache.score = build_tone_pcm(SFX_SCORE_HZ, SFX_SCORE_MS)
    sfx_cache.crash = build_tone_pcm(SFX_CRASH_HZ, SFX_CRASH_MS)
    sfx_cache.ready = build_tone_pcm(660, 120)
end

local function request_sfx(kind)
    local pcm = sfx_cache[kind]
    if pcm then
        sfx_pending = { pcm = pcm, tag = kind }
    end
end

local function drain_sfx()
    if not sfx_pending or not audio_output then
        return
    end

    local pending = sfx_pending
    local ok, err = audio_output:write(pending.pcm)
    if ok then
        sfx_pending = nil
        return
    end

    if err and not tostring(err):find("busy", 1, true) then
        print(string.format("[flappybird] WARN: %s write failed: %s",
            pending.tag or "sfx", tostring(err)))
        sfx_pending = nil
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

local screen, open_err = display.open()
if not screen then
    print("[flappybird] ERROR: display init failed: " .. open_err.message)
    return
end
local screen_info = screen:info()
local ctx

local screen_created = true

local function cleanup()
    if button_handle then
        pcall(button.off, button_handle)
        pcall(button.close, button_handle)
        button_handle = nil
    end

    if audio_output then
        pcall(audio_output.close, audio_output)
        audio_output = nil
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

local play_top = 0
local play_bottom = height - GROUND_HEIGHT
local play_height = play_bottom - play_top
local bird_x = math.floor(width * BIRD_X_RATIO)
local score = 0
local best_score = 0
local frame_count = 0
local state = "title"
local bird_y = math.floor(play_height * 0.45)
local bird_vy = 0
local spawn_timer_ms = 0
local pipes = {}
local cloud_offsets = {}
local particles = {}
local last_gap_top = nil

math.randomseed(os.time() + width * 13 + height * 17)

for i = 1, CLOUD_COUNT do
    cloud_offsets[i] = {
        x = ((i - 1) * width) // CLOUD_COUNT + math.random(0, 24),
        y = 42 + math.random(0, math.max(10, math.floor(play_height * 0.20))),
        size = 9 + math.random(0, 7),
        speed = 0.18 + math.random() * 0.24,
    }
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

local function snap_step(v, step)
    return (v // step) * step
end

local function new_pipe(x)
    local gap = math.max(PIPE_GAP_MIN, PIPE_GAP - math.min(score, PIPE_GAP - PIPE_GAP_MIN))
    local min_gap_top = PIPE_MARGIN
    local max_gap_top = play_bottom - gap - PIPE_MARGIN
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
    bird_y = math.floor(play_height * (state == "title" and 0.68 or 0.56))
    bird_vy = 0
    spawn_timer_ms = 0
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
    add_particles(4, false)
    request_sfx("flap")
end

local function update_particles()
    for i = #particles, 1, -1 do
        local particle = particles[i]
        particle.x = particle.x + particle.vx
        particle.y = particle.y + particle.vy
        particle.vy = particle.vy + 0.08
        particle.ttl = particle.ttl - 1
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
    local low_sky_y = math.floor(play_bottom * 0.56)
    if play_bottom > low_sky_y then
        ctx.fillStyle = COLORS.sky_low
        ctx:fillRect(0, low_sky_y, width, play_bottom - low_sky_y)
    end
    ctx.fillStyle = COLORS.sun_glow
    ctx:fillCircle(width - 46, 48, 25)
    ctx.fillStyle = COLORS.sun
    ctx:fillCircle(width - 46, 48, 17)

    ctx.fillStyle = COLORS.cloud
    for i = 1, CLOUD_COUNT do
        local cloud = cloud_offsets[i]
        local drift = math.floor((frame_count * cloud.speed + cloud.x) % (width + 64)) - 32
        draw_cloud(drift, cloud.y, cloud.size)
    end

    local horizon = play_bottom - 58
    ctx.fillStyle = COLORS.hill_light
    ctx:fillTriangle(0, play_bottom, math.floor(width * 0.18), horizon + 8, math.floor(width * 0.42), play_bottom)
    ctx.fillStyle = COLORS.hill_dark
    ctx:fillTriangle(math.floor(width * 0.24), play_bottom, math.floor(width * 0.52), horizon - 10, math.floor(width * 0.82), play_bottom)
    ctx.fillStyle = COLORS.hill_light
    ctx:fillTriangle(math.floor(width * 0.64), play_bottom, math.floor(width * 0.86), horizon + 12, width, play_bottom)
    ctx.fillStyle = COLORS.shrub
    ctx:fillCircle(32, play_bottom - 17, 25)
    ctx:fillCircle(78, play_bottom - 12, 22)
    ctx:fillCircle(width - 54, play_bottom - 15, 28)

    ctx.fillStyle = COLORS.ground
    ctx:fillRect(0, play_bottom, width, GROUND_HEIGHT)
    ctx.fillStyle = COLORS.dirt
    ctx:fillRect(0, play_bottom + 10, width, GROUND_HEIGHT - 10)
    ctx.fillStyle = COLORS.dirt_edge
    ctx:fillRect(0, play_bottom + 10, width, 4)

    local stripe_w = 18
    local offset = (frame_count * 2) % (stripe_w * 2)
    ctx.fillStyle = COLORS.dirt_stripe
    for x = 0, width + stripe_w, stripe_w * 2 do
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

    ctx.fillStyle = COLORS.pipe_outline
    if top_h + 8 > 0 then ctx:fillRoundRect(x, -8, PIPE_WIDTH, top_h + 8, 8) end
    ctx.fillStyle = COLORS.pipe
    if top_h + 6 > 0 then ctx:fillRoundRect(x + 2, -8, PIPE_WIDTH - 4, top_h + 6, 6) end
    ctx.fillStyle = COLORS.pipe_shade
    ctx:fillRect(x + PIPE_WIDTH - 9, 0, 7, math.max(0, top_h - 10))
    ctx.fillStyle = COLORS.pipe_highlight
    ctx:fillRoundRect(x + 6, 0, 5, math.max(0, top_h - 18), 2)
    ctx.fillStyle = COLORS.pipe_outline
    ctx:fillRoundRect(cap_x, top_h - 16, cap_w, 16, 6)
    ctx.fillStyle = COLORS.pipe_cap
    ctx:fillRoundRect(cap_x + 2, top_h - 14, cap_w - 4, 12, 4)

    ctx.fillStyle = COLORS.pipe_outline
    if bottom_h + 8 > 0 then ctx:fillRoundRect(x, bottom_y, PIPE_WIDTH, bottom_h + 8, 8) end
    ctx.fillStyle = COLORS.pipe
    if bottom_h + 6 > 0 then ctx:fillRoundRect(x + 2, bottom_y + 2, PIPE_WIDTH - 4, bottom_h + 6, 6) end
    ctx.fillStyle = COLORS.pipe_shade
    ctx:fillRect(x + PIPE_WIDTH - 9, bottom_y + 10, 7, math.max(0, bottom_h - 10))
    ctx.fillStyle = COLORS.pipe_highlight
    ctx:fillRoundRect(x + 6, bottom_y + 18, 5, math.max(0, bottom_h - 18), 2)
    ctx.fillStyle = COLORS.pipe_outline
    ctx:fillRoundRect(cap_x, bottom_y, cap_w, 16, 6)
    ctx.fillStyle = COLORS.pipe_cap
    ctx:fillRoundRect(cap_x + 2, bottom_y + 2, cap_w - 4, 12, 4)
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
    local wing_up = ((frame_count // 3) % 4) < 2
    local wing_shift = wing_up and WING_UP_SHIFT or WING_DOWN_SHIFT
    local bob = state == "title" and math.floor(math.sin(frame_count * 0.14) * 4) or 0

    ctx:save()
    ctx:translate(bird_x, math.floor(bird_y) + bob)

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
    ctx.fillStyle = c.iris
    ctx:fillRoundRect(bird_scale(18), bird_scale(-14), bird_scale(6), bird_scale(14), bird_scale(3))
    ctx.fillStyle = c.pupil
    ctx:fillRoundRect(bird_scale(21), bird_scale(-10), bird_scale(5), bird_scale(9), bird_scale(2))
    ctx.fillStyle = c.white
    ctx:fillRect(bird_scale(21), bird_scale(-11), bird_scale(3), bird_scale(3))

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
    local pill_w = 70
    local pill_x = width - pill_w - 10
    ctx.fillStyle = COLORS.best_shadow
    ctx:fillRoundRect(pill_x + 2, 12, pill_w, 30, 10)
    ctx.fillStyle = COLORS.panel
    ctx:fillRoundRect(pill_x, 10, pill_w, 30, 10)
    ctx.textAlign = "left"
    ctx.textBaseline = "top"
    ctx.font = "9px sans-serif"
    ctx.fillStyle = COLORS.best_label
    ctx:fillText("BEST", pill_x + 8, 14)
    ctx.font = "15px sans-serif"
    ctx.fillStyle = COLORS.text
    ctx:fillText(tostring(best_score), pill_x + 43, 13)

    if state == "playing" then
        local score_text = tostring(score)
        ctx.textAlign = "center"
        ctx.font = "34px sans-serif"
        ctx.fillStyle = COLORS.score_shadow
        ctx:fillText(score_text, width / 2 + 2, 10)
        ctx.fillStyle = COLORS.white
        ctx:fillText(score_text, width / 2, 8)
    end
end

local PANEL_WIDTH = math.min(width - 32, 276)
local TITLE_BOX = { maxWidth = PANEL_WIDTH - 28 }
local DETAIL_BOX = { maxWidth = PANEL_WIDTH - 32, ellipsis = true }

local function draw_center_panel(title, detail, action, accent_color)
    local panel_w = PANEL_WIDTH
    local panel_h = 116
    local panel_x = (width - panel_w) // 2
    local panel_y = state == "title" and 52 or 70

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
    ctx:fillRoundRect(panel_x + 16, panel_y + 13, 46, 6, 3)
    local center_x = panel_x + panel_w / 2
    ctx.textAlign = "center"
    ctx.textBaseline = "middle"
    ctx.font = "24px sans-serif"
    ctx.fillStyle = COLORS.text
    ctx:fillTextBox(title, center_x, panel_y + 37, TITLE_BOX)
    ctx.font = "12px sans-serif"
    ctx.fillStyle = COLORS.panel_detail
    ctx:fillTextBox(detail, center_x, panel_y + 61, DETAIL_BOX)

    local button_w = math.min(170, panel_w - 48)
    local button_x = panel_x + (panel_w - button_w) // 2
    ctx.fillStyle = accent_color
    if button_w > 0 then ctx:fillRoundRect(button_x, panel_y + 79, button_w, 27, 10) end
    ctx.font = "13px sans-serif"
    ctx.fillStyle = COLORS.white
    ctx:fillText(action, center_x, panel_y + 92)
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
    screen:beginFrame(FRAME_OPTIONS)
    draw_background()

    for i = 1, #pipes do
        draw_pipe(pipes[i])
    end

    draw_particles()
    draw_bird()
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
    if score > best_score then
        best_score = score
    end
    add_particles(10, true)
    request_sfx("crash")
    state = "crashed"
end

local function update_playing()
    bird_vy = bird_vy + GRAVITY
    bird_y = bird_y + bird_vy
    spawn_timer_ms = spawn_timer_ms + FRAME_MS

    if spawn_timer_ms >= PIPE_SPAWN_MS then
        spawn_timer_ms = spawn_timer_ms - PIPE_SPAWN_MS
        pipes[#pipes + 1] = new_pipe(width + PIPE_WIDTH + 8)
    end

    for i = #pipes, 1, -1 do
        local pipe = pipes[i]
        pipe.x = pipe.x - PIPE_SPEED - math.min(score * 0.04, 1.0)

        if not pipe.scored and pipe.x + PIPE_WIDTH < bird_x then
            pipe.scored = true
            score = score + 1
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
    button_handle, button_err = button.new(BUTTON_PIN, button_active_level)
    if not button_handle then
        print("[flappybird] ERROR: button.new failed on gpio " .. tostring(BUTTON_PIN) .. ": " .. tostring(button_err))
        return false
    end

    local level, level_err = button.get_key_level(button_handle)
    if level == nil then
        print("[flappybird] ERROR: button.get_key_level failed: " .. tostring(level_err))
        cleanup()
        return false
    end
    button_last_level = level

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
        local level, level_err = button.get_key_level(button_handle)
        if level == nil then
            print("[flappybird] ERROR: button.get_key_level failed: " .. tostring(level_err))
            return nil
        end

        local tapped = level == button_active_level and button_last_level ~= button_active_level
        button_last_level = level
        return tapped
    end

    return false
end

local function init_audio()
    if not audio_ok then
        print("[flappybird] WARN: require(audio) failed")
        return
    end

    local ok_out, output, output_err = pcall(function()
        return audio.open_output({
            sample_rate = OUTPUT_SAMPLE_RATE,
            volume = SOUND_VOLUME,
        })
    end)
    if not ok_out then
        print("[flappybird] WARN: audio init failed: " .. tostring(output))
        return
    end
    if not output then
        print("[flappybird] WARN: audio init failed: " .. tostring(output_err))
        return
    end

    local info = output:info()
    print(string.format("[flappybird] audio %dHz/%dch/%dbit (requested %dHz)",
        info.sample_rate, info.channels, info.bits, OUTPUT_SAMPLE_RATE))

    audio_output = output
    init_sfx_cache()
    request_sfx("ready")
end

local run_ok, run_err = xpcall(function()
    if not init_input() then
        return
    end

    ctx = screen:getContext("2d")
    ctx.lineWidth = STROKE_WIDTH
    init_audio()
    reset_round("title")

    print(string.format("[flappybird] ready screen=%dx%d run_ms=%d", width, height, RUN_TIME_MS))
    if input_mode == "display_touch" then
        print("[flappybird] display touch ready, tap anywhere to flap, tap after crashing to restart")
    else
        print(string.format("[flappybird] button gpio=%d active_level=%d", BUTTON_PIN, button_active_level))
    end

    -- The simulation advances one fixed step per frame, so each frame is paced to FRAME_MS.
    for _ = 1, RUN_TIME_MS // FRAME_MS do
        local frame_started = time.millis()
        drain_sfx()

        local tapped = consume_input_tap()
        if tapped == nil then
            break
        end

        if tapped then
            if state == "title" then
                reset_round("playing")
                flap()
            elseif state == "playing" then
                flap()
            elseif state == "crashed" then
                reset_round("playing")
                flap()
            end
        end

        if state == "playing" then
            update_playing()
        end

        update_particles()
        render()
        frame_count = frame_count + 1
        local rest = FRAME_MS - (time.millis() - frame_started)
        if rest > 0 then time.sleep_ms(rest) end
    end
end, tostring)

cleanup()
if not run_ok then
    print("[flappybird] ERROR: " .. tostring(run_err))
end
print("[flappybird] done")
