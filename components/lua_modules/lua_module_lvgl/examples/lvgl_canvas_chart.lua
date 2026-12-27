-- Live chart drawn by display inside an LVGL interface. LVGL owns the screen and the widgets; the plot is
-- drawn into a display.OffscreenCanvas, uploaded once with set_pixels(canvas), and afterwards only the
-- plot area is copied with set_pixels(canvas, rect). Runs as a finite lua_exec job.
-- args: { duration_ms = 8000 }
local display = require("display")
local lvgl = require("lvgl")
local time = require("time")

local options = type(args) == "table" and args or {}
local DURATION_MS = math.tointeger(options.duration_ms) or 8000
local TICK_MS = 40
local MARGIN = 12
local TOP_H = 56
local BOTTOM_H = 56
local HEADER_H = 20
local SAMPLE_STEP = 4
local DOT_RADIUS = 4
local BG = "#0f172a"
local LINE = "#38bdf8"

local canvas, plot_bg
local frames, samples_pushed = 0, 0

lvgl.init()
local ok, err = pcall(function()
    local scr = lvgl.create_screen()
    scr:set_style({ bg_color = BG })
    local width, height = scr:get_size()

    local title = lvgl.label(scr, { text = "Signal", align = "top_left", x = MARGIN, y = MARGIN + 8, style = { text_color = "#f5f7fa" } })
    local pause = lvgl.button(scr, { text = "Pause", align = "top_right", x = -MARGIN, y = MARGIN, w = 96, h = 36 })
    local amplitude = lvgl.slider(scr, { align = "bottom_mid", y = -20, w = width - MARGIN * 4, h = 16, min = 10, max = 100, value = 70 })

    local w, h = width - MARGIN * 2, height - TOP_H - BOTTOM_H
    local plot_h = h - HEADER_H
    local plot_rect = { x = 0, y = HEADER_H, w = w, h = plot_h }
    local chart = lvgl.image(scr, { x = MARGIN, y = TOP_H, w = w, h = h })

    -- The plot background (gradient and grid) is drawn once and copied under every frame.
    plot_bg = display.OffscreenCanvas(w, plot_h, { format = "rgb565" })
    local bg_ctx = plot_bg:getContext("2d")
    local fade = bg_ctx:createLinearGradient(0, 0, 0, plot_h)
    fade:addColorStop(0, "#1e293b")
    fade:addColorStop(1, BG)
    bg_ctx.fillStyle = fade
    bg_ctx:fillRect(0, 0, w, plot_h)
    bg_ctx.strokeStyle = "#334155"
    for i = 1, 3 do
        local y = math.floor(plot_h * i / 4) + 0.5
        bg_ctx:line(0, y, w, y)
    end

    canvas = display.OffscreenCanvas(w, h, { format = "rgb565" })
    local ctx = canvas:getContext("2d")
    ctx.fillStyle = BG
    ctx:fillRect(0, 0, w, HEADER_H)
    ctx.font = "12px sans-serif"
    ctx.textBaseline = "middle"
    ctx.fillStyle = "#94a3b8"
    ctx:fillText("display.OffscreenCanvas", 4, HEADER_H / 2)
    ctx.textAlign = "right"
    ctx:fillText("lvgl image:set_pixels", w - 4, HEADER_H / 2)
    ctx.strokeStyle = LINE
    ctx.lineWidth = 2
    ctx.lineJoin = "round"

    local count = (w - DOT_RADIUS * 2) // SAMPLE_STEP + 1
    local samples, phase = {}, 0
    for i = 1, count do samples[i] = 0 end

    local function draw_plot()
        ctx:drawImage(plot_bg, 0, HEADER_H)
        local mid, scale = HEADER_H + plot_h / 2, plot_h / 2 - DOT_RADIUS * 2
        ctx:beginPath()
        for i = 1, count do
            local x, y = (i - 1) * SAMPLE_STEP, mid - samples[i] * scale
            if i == 1 then ctx:moveTo(x, y) else ctx:lineTo(x, y) end
        end
        ctx:stroke()
        ctx.fillStyle = "#f5f7fa"
        ctx:fillCircle((count - 1) * SAMPLE_STEP, mid - samples[count] * scale, DOT_RADIUS)
    end

    draw_plot()
    chart:set_pixels(canvas)

    local paused = false
    pause:on("clicked", function()
        paused = not paused
        pause:set_text(paused and "Resume" or "Pause")
    end)
    scr:load()

    local deadline = time.millis() + DURATION_MS
    while time.millis() < deadline do
        lvgl.process_events(TICK_MS)
        if not paused then
            phase = phase + 0.2
            local value = amplitude:get_value() / 100 * (0.65 * math.sin(phase) + 0.35 * math.sin(phase * 0.37))
            table.remove(samples, 1)
            samples[count] = value
            samples_pushed = samples_pushed + 1
            title:set_text(string.format("Signal %+.2f", value))
            draw_plot()
            chart:set_pixels(canvas, plot_rect)
            frames = frames + 1
        end
    end
end)

if canvas then canvas:close() end
if plot_bg then plot_bg:close() end
lvgl.deinit()
if not ok then error(err, 0) end
return { frames = frames, samples = samples_pushed }
