-- Backlight preview, desktop themes and system language.
local lvgl = require("lvgl")
local system = require("system")
local settings = require("settings")
local W = require("ui.widgets")
local choices = require("ui.choices")
local S = lvgl.SYMBOL
local M = {}

-- Draw small representations of the built-in desktops without loading wallpaper bitmaps.
local function preview(parent, ctx, item, selected, select)
    local m, c = ctx.M, ctx.C
    local tile = lvgl.container(parent, {
        w = 1, h = "100%", flex = { flow = "column", grow = 1 },
        style = { main = selected and ctx.st.active or ctx.st.card, pressed = ctx.st.pressed },
        on = { clicked = select },
    })
    tile:set_style({ bg_opa = 255, pad = m.gap, pad_row = m.gap // 2, border_width = 2, border_color = selected and c.accent or c.panel })
    local clock = item.id == "clock"
    local art = lvgl.container(tile, {
        w = "100%", h = 1, flex = { flow = "row", main = "center", cross = "center", track = "center", grow = 1 },
        style = { bg_color = clock and "#392e50" or "#182944", radius = m.gap, pad_column = m.gap // 2 },
    })
    if clock then
        lvgl.label(art, { text = os.date("%H:%M"), style = ctx.st.title })
        lvgl.label(art, { text = S.MOON, style = { text_color = ctx.C.warn } })
    else
        W.badge(art, ctx, S.WIFI, c.wifi, m.badge)
        W.badge(art, ctx, S.SUN, c.display, m.badge)
        W.badge(art, ctx, S.CLOCK, c.time_lang, m.badge)
    end
    local footer = W.line(tile, m.gap)
    local name = lvgl.label(footer, { text = item.name or item.id, w = 1, long_mode = "dot", style = ctx.st.text })
    name:set_flex_grow(1)
    if selected then lvgl.label(footer, { text = S.CHECK_CIRCLE, style = { text_color = c.accent } }) end
end

local function themes(page, ctx, app)
    local t, m = app.i18n.t, ctx.M
    local list = system.theme.list()
    if not list or #list == 0 then return end
    local current = settings.get("theme_id")
    if not current or current == "" then current = system.theme.current() end
    local function select(id)
        if id == current then return end
        -- Home applies the persisted selection after the foreground App releases the display.
        local ok, err = settings.set("theme_id", id)
        if ok then
            app:toast(t("theme_saved"), "success")
            app.dirty = true
        else
            app:toast((err and err.message) or t("op_failed"), "danger")
        end
    end
    local items, label = {}, current
    for _, item in ipairs(list) do
        items[#items + 1] = { id = item.id, label = item.name or item.id }
        if item.id == current then label = item.name or item.id end
    end
    if not ctx.C.mono and m.inner_w >= 320 and #list == 2 and list[1].id == "classic" and list[2].id == "clock" then
        W.section_title(page, ctx, t("theme"))
        local row = W.line(page, m.gap, 2 * m.row_h)
        for _, item in ipairs(list) do
            preview(row, ctx, item, item.id == current, function() select(item.id) end)
        end
    else
        choices.picker(page, app, t("theme"), label, items, current, select)
    end
end

function M.render(parent, ctx, app)
    local t = app.i18n.t
    local page = W.scroll_page(parent, ctx)
    local info = system.backlight and system.backlight.info()
    if info and info.supported and info.dimmable then
        -- Keep the screen visible even at the lowest slider position.
        W.slider_card(page, ctx, {
            title = t("brightness"), icon = S.SUN, color = ctx.C.warn,
            value = math.max(5, info.brightness or 80), min = 5, max = 100, unit = "%",
            on_preview = system.backlight.set,
            on_commit = function(v)
                local ok, err = settings.set("display_brightness", v)
                if not ok then
                    app:toast((err and err.message) or t("op_failed"), "danger")
                    return false
                end
                app:refresh_summary()
                return true
            end,
        })
    elseif system.backlight then
        lvgl.label(W.card(page, ctx, true), { text = t("no_backlight"), w = "100%", style = ctx.st.sub })
    end
    if system.theme then themes(page, ctx, app) end
    choices.language(page, app)
end

return M
