local time = require("time")
local lvgl = require("lvgl")
local storage = require("storage")

lvgl.init({
    buffer_lines = 10,
    tick_ms = 5,
    task_period_ms = 10,
})

local ok, err = pcall(function()
    local font_path = storage.join_path(storage.get_root_dir(), "fonts/NotoSansSC-Regular.ttf")
    if not storage.exists(font_path) then
        error("missing test font: place a TTF at " .. font_path)
    end

    local font18 = lvgl.font_load(font_path, {
        size = 18,
        cache_size = 128,
    })
    local font24 = lvgl.font_load(font_path, {
        size = 24,
        cache_size = 128,
    })
    local font36 = lvgl.font_load(font_path, {
        size = 36,
        cache_size = 128,
    })

    local scr = lvgl.create_screen()
    local width = scr:get_size()
    scr:set_style({
        bg_color = "#101820",
    })

    local title = lvgl.label(scr, {
        text = "LVGL TinyTTF 中文字号",
        align = "top_mid",
        x = 0,
        y = 16,
        w = width - 24,
        h = 36,
        style = { text_color = "#f5f7fa", font = font24 },
    })

    local small = lvgl.label(scr, {
        text = "18px  你好，ESP-Claw",
        align = "center",
        x = 0,
        y = -48,
        w = width - 24,
        h = 32,
        style = { text_color = "#c7d2fe", font = font18 },
    })

    local medium = lvgl.label(scr, {
        text = "24px  你好，ESP-Claw",
        align = "center",
        x = 0,
        y = -8,
        w = width - 24,
        h = 40,
        style = { text_color = "#ffffff", font = font24 },
    })

    local large = lvgl.label(scr, {
        text = "36px  你好，ESP-Claw",
        align = "center",
        x = 0,
        y = 48,
        w = width - 24,
        h = 56,
        style = { text_color = "#fde68a", font = font36 },
    })

    local hint = lvgl.label(scr, {
        text = "font: DATA/fonts/NotoSansSC-Regular.ttf",
        align = "bottom_mid",
        x = 0,
        y = -24,
        w = width - 24,
        h = 32,
        style = { text_color = "#9fb3c8" },
    })
    assert(title and small and medium and large and hint)

    scr:load()
    time.sleep_ms(8000)
end)

lvgl.deinit()

if not ok then
    error(err)
end
