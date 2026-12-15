local lvgl = require("lvgl")
local time = require("time")

local DEFAULT_DISPLAY_MS = 3000
local MAX_DISPLAY_MS = 20000
local MAX_TEXT_BYTES = 255

local text = args and args.text
local display_ms = args and args.display_ms
if type(text) ~= "string" or text == "" or #text > MAX_TEXT_BYTES or text:find("\0", 1, true) then
    return nil, { code = "invalid_argument", field = "text", message = "Expected 1 to 255 bytes of reminder text without NUL" }
end
if display_ms == nil then display_ms = DEFAULT_DISPLAY_MS end
if type(display_ms) ~= "number" or display_ms < 1 or display_ms > MAX_DISPLAY_MS or display_ms % 1 ~= 0 then
    return nil, { code = "invalid_argument", field = "display_ms", message = "Expected an integer from 1 to 20000" }
end

local function show()
    local screen = lvgl.create_screen()
    local width = screen:get_size()
    screen:set_style({ bg_color = "#101820" })
    local font = lvgl.font_load({ size = 24 })
    lvgl.label(screen, {
        text = text,
        w = width - 24,
        align = "center",
        style = {
            text_align = "center",
            text_color = "#ffffff",
            font = font,
        },
    })
    screen:load()
    time.sleep_ms(display_ms)
    return { status = "displayed" }
end

lvgl.init()
local ok, result, detail = pcall(show)
lvgl.deinit()
if not ok then error(result, 0) end
return result, detail
