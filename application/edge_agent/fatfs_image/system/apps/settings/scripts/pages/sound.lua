-- Sound page: output volume with soft tone preview and mic gain.
local lvgl = require("lvgl")
local settings = require("settings")
local ok_audio, audio = pcall(require, "audio")
local ok_thread, thread = pcall(require, "thread")
local W = require("ui.widgets")

local M = {}

local function play_beep()
    if not (ok_audio and ok_thread and audio.open_output and audio.pcm and thread.ipc) then
        return
    end
    pcall(function()
        local out <close> = audio.open_output({ sample_rate = 16000, channels = 1, bits = 16, gain = 0.5 })
        if not out then return end
        local samples = 800 -- 50 ms at 16 kHz
        local buf <close> = thread.ipc.buffer(samples * 2)
        if not buf then return end
        audio.pcm.tone(buf, samples * 2, {
            freq_hz = 880, sample_rate = 16000, channels = 1, bits = 16, gain = 0.25, wave = "sine",
        })
        out:write(buf, samples * 2, 100)
        out:drain(200)
    end)
end

local function capabilities()
    local info = ok_audio and audio.info and audio.info()
    return info and info.capabilities or {}
end

function M.available()
    local caps = capabilities()
    return caps.output == true or caps.input == true
end

function M.summary()
    local caps = capabilities()
    if caps.output then
        local volume = audio.output_volume()
        return volume and volume .. "%" or ""
    end
    local gain = caps.input and audio.input_gain()
    return gain and math.floor(gain + 0.5) .. " dB" or ""
end

function M.render(parent, ctx, app)
    local t = app.i18n.t
    local page = W.scroll_page(parent, ctx)

    local caps = capabilities()
    if not caps.output and not caps.input then
        local card = W.card(page, ctx, true)
        lvgl.label(card, { text = t("no_audio"), w = "100%", style = ctx.st.sub, long_mode = "wrap" })
        return
    end

    if caps.output then
        W.section_title(page, ctx, t("output_section"))
        local vol = audio.output_volume() or 80

        W.slider_card(page, ctx, {
            title = t("output_volume"), icon = lvgl.SYMBOL.VOLUME_MAX, color = ctx.C.danger,
            value = vol, min = 0, max = 100, unit = "%",
            on_preview = function(v)
                audio.output_volume(v)
            end,
            on_commit = function(v)
                local ok, err = settings.set("audio_output_volume", v)
                if not ok then
                    app:toast((err and err.message) or t("op_failed"), "danger")
                    return false
                end
                if v > 0 then play_beep() end
                app:refresh_summary()
                return true
            end,
        })
    end

    if caps.input then
        W.section_title(page, ctx, t("input_section"))
        local gain = math.floor((audio.input_gain() or 30) + 0.5)

        W.slider_card(page, ctx, {
            title = t("input_gain"), icon = lvgl.SYMBOL.MICROPHONE, color = ctx.C.accent,
            value = gain, min = 0, max = 42, unit = " dB",
            on_preview = function(v)
                audio.input_gain(v)
            end,
            on_commit = function(v)
                local ok, err = settings.set("audio_input_gain", v)
                if not ok then
                    app:toast((err and err.message) or t("op_failed"), "danger")
                    return false
                end
                app:refresh_summary()
                return true
            end,
        })
    end
end

return M
