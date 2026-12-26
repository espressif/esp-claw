-- Local time, synchronization and regional preferences.
local lvgl = require("lvgl")
local settings = require("settings")
local time = require("time")
local i18n = require("i18n")
local choices = require("ui.choices")
local W = require("ui.widgets")
local M = {}

local function clock_text(app)
    local clock = time.clock and time.clock()
    if not clock or not clock.valid then return app.i18n.t("clock_unsynced"), "" end
    return os.date("%H:%M:%S"), os.date("%Y-%m-%d")
end

function M.render(parent, ctx, app)
    local t, m = app.i18n.t, ctx.M
    local page = W.scroll_page(parent, ctx)
    local card = W.card(page, ctx, true)
    local clock, date = clock_text(app)
    local wide = m.inner_w >= 320
    local line = wide and W.line(card, m.gap) or card
    local col = lvgl.container(line, {
        w = wide and 1 or "100%", h = "content", flex = { flow = "column", grow = wide and 1 or 0 },
    })
    app.live_clock_label = lvgl.label(col, { text = clock, style = m.narrow and ctx.st.title or ctx.st.hero })
    app.live_date_label = lvgl.label(col, { text = date, style = ctx.st.sub })
    if time.sync then
        W.button(line, ctx, t("sync_now"), function()
            local ok, err = time.sync()
            if ok then app:toast(t("sync_started"), "success")
            else app:toast((err and err.message) or t("op_failed"), "danger") end
        end, "accent", wide and ctx.font:measure(t("sync_now")) + 2 * m.gap or "100%")
    end

    local enabled = settings.get("time_sync_enabled")
    if enabled ~= nil then
        W.switch_row(W.card(page, ctx, false), ctx, {
            title = t("auto_sync"), checked = enabled == true,
            on_change = function(value)
                local ok, err = settings.set("time_sync_enabled", value)
                if not ok then
                    app:toast((err and err.message) or t("op_failed"), "danger")
                    app.dirty = true
                else
                    app:toast(t("saved"), "success")
                end
            end,
        })
    end
    local current = settings.get("time_timezone") or "CST-8"
    local items = {}
    for _, zone in ipairs(i18n.TIMEZONES) do
        items[#items + 1] = { id = zone.id, label = app.i18n.tz_label(zone.id) }
    end
    choices.picker(page, app, t("timezone"), app.i18n.tz_label(current), items, current, function(id)
        local ok, err = settings.set("time_timezone", id)
        if ok then
            app:toast(t("saved"), "success")
            app.dirty = true
        else
            app:toast((err and err.message) or t("op_failed"), "danger")
        end
    end)
    choices.language(page, app)
end

function M.tick(app)
    if app.live_clock_label then
        local clock, date = clock_text(app)
        app.live_clock_label:set_text(clock)
        if app.live_date_label:get_text() ~= date then app.live_date_label:set_text(date) end
    end
end

return M
