local lvgl = require("lvgl")
local time = require("time")

local DEFAULT_DISPLAY_MS = 3000
local MAX_DISPLAY_MS = 20000
local MAX_TEXT_BYTES = 255
local CHIME_SAMPLE_RATE = 16000
local CHIME_BYTES = 5760 -- 180 ms of 16-bit mono PCM
local CHIME_FREQ_HZ = 880
local CHIME_GAIN = 0.35
local CHIME_DRAIN_MS = 1000

local text = args and args.text
local display_ms = args and args.display_ms
local sound = args and args.sound
if type(text) ~= "string" or text == "" or #text > MAX_TEXT_BYTES or text:find("\0", 1, true) then
    return nil, { code = "invalid_argument", field = "text", message = "Expected 1 to 255 bytes of reminder text without NUL" }
end
if display_ms == nil then display_ms = DEFAULT_DISPLAY_MS end
if type(display_ms) ~= "number" or display_ms < 1 or display_ms > MAX_DISPLAY_MS or display_ms % 1 ~= 0 then
    return nil, { code = "invalid_argument", field = "display_ms", message = "Expected an integer from 1 to 20000" }
end
if sound == nil then sound = false end
if type(sound) ~= "boolean" then
    return nil, { code = "invalid_argument", field = "sound", message = "Expected a boolean" }
end

-- Play a short chime; degrade silently when audio output is unavailable.
local function play_chime()
    local ok, played = pcall(function()
        local audio = require("audio")
        local ipc = require("thread").ipc
        local output <close> = assert(audio.open_output({ sample_rate = CHIME_SAMPLE_RATE, channels = 1, bits = 16 }))
        local buf <close> = assert(ipc.buffer(CHIME_BYTES))
        audio.pcm.tone(buf, CHIME_BYTES, { sample_rate = CHIME_SAMPLE_RATE, channels = 1, freq_hz = CHIME_FREQ_HZ, gain = CHIME_GAIN })
        audio.pcm.gain(buf, CHIME_BYTES, 1.0, 0.0)
        assert(output:write(buf, CHIME_BYTES) == CHIME_BYTES)
        assert(output:drain(CHIME_DRAIN_MS))
        return true
    end)
    return ok and played == true
end

local C = {
    bg_top = "#090d12",
    bg_bot = "#111b24",
    card = "#141d26",
    card_border = "#283848",
    divider = "#22303e",
    badge_bg = "#143026",
    badge_border = "#43e98b80",
    accent = "#43e98b",
    accent_end = "#2dd4bf",
    track = "#22303c",
    text = "#f5f7f8",
    muted = "#8ea0b0",
    hint = "#64748b",
}

local function pick_body_font(text_value, max_w, max_h, wide)
    local sizes = wide and { 24, 20, 16, 14 } or { 20, 16, 14 }
    local font, mh
    for _, sz in ipairs(sizes) do
        font = lvgl.font_load({ size = sz, cache_size = 64 })
        local _, h = font:measure(text_value, { max_width = max_w, line_space = 5 })
        mh = h
        if h <= max_h then
            return font, h
        end
    end
    return font, mh
end

local function show()
    local screen = lvgl.create_screen()
    local width, height = screen:get_size()
    local compact = width < 220 or height < 180
    local pad_x = compact and 12 or 18
    local card_w = math.min(width - (compact and 16 or 28), 360)
    local inner_w = card_w - pad_x * 2
    local max_card_h = height - (compact and 16 or 24)
    local chrome_h = compact and 84 or 126
    local max_body_h = math.max(36, max_card_h - chrome_h)

    screen:set_flag("scrollable", false)
    screen:set_style({
        bg_color = C.bg_top,
        bg_grad_color = C.bg_bot,
        bg_grad_dir = "ver",
    })

    local ui_font = lvgl.font_load({ size = compact and 12 or 14, cache_size = 48 })
    local body_font, measured_h = pick_body_font(text, inner_w, max_body_h, width >= 280)
    local overflow = measured_h > max_body_h

    local dismissed = false
    local completed = false
    local function dismiss()
        dismissed = true
    end
    screen:on("clicked", dismiss)

    local enter_ms = display_ms >= 300 and math.min(220, math.floor(display_ms / 3)) or 0
    local card = lvgl.container(screen, {
        align = "center",
        y = enter_ms > 0 and 14 or 0,
        w = card_w,
        h = "content",
        style = {
            max_height = max_card_h,
            bg_color = C.card,
            radius = compact and 14 or 18,
            border_width = 1,
            border_color = C.card_border,
            shadow_width = 24,
            shadow_color = "#00000099",
            shadow_offset_y = 8,
            pad_left = pad_x,
            pad_right = pad_x,
            pad_top = compact and 10 or 14,
            pad_bottom = compact and 10 or 12,
            opa = enter_ms > 0 and 0 or 255,
        },
        flex = { flow = "column", main = "start", cross = "center", track = "start" },
        on = { clicked = dismiss },
    })
    card:set_style({ pad_row = compact and 8 or 10 })

    -- Header: circular bell badge + "提醒" on left, HH:MM clock on right
    local header = lvgl.container(card, {
        w = "100%",
        h = "content",
        flex = { flow = "row", main = "space_between", cross = "center" },
    })
    local title_group = lvgl.container(header, {
        w = "content",
        h = "content",
        flex = { flow = "row", main = "start", cross = "center" },
    })
    title_group:set_style({ pad_column = 8 })

    local badge_sz = compact and 22 or 28
    local badge = lvgl.container(title_group, {
        w = badge_sz,
        h = badge_sz,
        style = {
            bg_color = C.badge_bg,
            border_width = 1,
            border_color = C.badge_border,
            radius = math.floor(badge_sz / 2),
        },
    })
    lvgl.label(badge, {
        text = lvgl.SYMBOL.BELL,
        align = "center",
        style = { text_color = C.accent, font = ui_font },
    })
    lvgl.label(title_group, {
        text = "提醒",
        style = { text_color = C.accent, font = ui_font },
    })
    lvgl.label(header, {
        text = os.date("%H:%M"),
        style = { text_color = C.muted, font = ui_font },
    })

    -- Hairline divider
    lvgl.container(card, {
        w = "100%",
        h = 1,
        style = { bg_color = C.divider },
    })

    -- Message body (centers vertically when short, scrolls smoothly if > max_body_h)
    local body_box = lvgl.container(card, {
        w = "100%",
        h = overflow and max_body_h or "content",
        style = {
            min_height = compact and 36 or 52,
            pad_top = 4,
            pad_bottom = 4,
        },
        flex = { flow = "column", main = overflow and "start" or "center", cross = "center" },
        scroll = overflow and { dir = "ver", scrollbar = "auto" } or nil,
        on = { clicked = dismiss },
    })
    lvgl.label(body_box, {
        text = text,
        w = "100%",
        long_mode = "wrap",
        style = {
            text_align = "center",
            text_color = C.text,
            text_line_space = 5,
            font = body_font,
        },
    })

    -- Countdown progress bar
    local bar = lvgl.bar(card, {
        w = "100%",
        h = 4,
        min = 0,
        max = 1000,
        value = 1000,
        style = {
            main = { bg_color = C.track, radius = 2 },
            indicator = {
                bg_color = C.accent,
                bg_grad_color = C.accent_end,
                bg_grad_dir = "hor",
                radius = 2,
            },
        },
    })

    if not compact then
        lvgl.label(card, {
            text = "轻触关闭",
            style = { text_color = C.hint, font = ui_font },
        })
    end

    screen:load()
    local sound_played = sound and play_chime() or false

    if enter_ms > 0 then
        card:animate({ prop = "opa", from = 0, to = 255, duration = enter_ms, easing = "ease_out" })
        card:animate({ prop = "y", from = 14, to = 0, duration = enter_ms, easing = "ease_out" })
    end
    bar:animate({
        prop = "value",
        from = 1000,
        to = 0,
        duration = display_ms,
        easing = "linear",
        on_complete = function() completed = true end,
    })

    local start_ms = time.millis()
    while not dismissed and not completed and time.elapsed_ms(start_ms) < display_ms do
        lvgl.process_events(30, 16)
    end
    return { status = "displayed", dismissed = dismissed, sound = sound, sound_played = sound_played }
end

lvgl.init()
local ok, result, detail = pcall(show)
lvgl.deinit()
if not ok then error(result, 0) end
return result, detail
