-- Keep the same language picker on both settings pages.
local settings = require("settings")
local i18n = require("i18n")
local W = require("ui.widgets")
local M = {}

function M.picker(parent, app, title, value, items, current, select)
    local ctx = app.ctx
    W.row(W.card(parent, ctx, false), ctx, {
        title = title, value = value, arrow = true, hide_partial = ctx.M.narrow,
        on_click = function()
            local list = W.scroll_page(app:open_modal(title), ctx)
            local card = W.card(list, ctx, false)
            for i, item in ipairs(items) do
                local m = ctx.M
                local available = m.inner_w - 2 * m.inset - (item.id == current and m.font + m.gap or 0)
                local _, height = ctx.font:measure(item.label, { max_width = available })
                W.row(card, ctx, {
                    title = item.label, checked = item.id == current, separator = i < #items, wrap = true,
                    h = math.max(m.row_h, height + 2 * m.gap),
                    on_click = function()
                        app:close_modal()
                        if current ~= item.id then select(item.id) end
                    end,
                })
            end
        end,
    })
end

function M.language(parent, app)
    local t = app.i18n.t
    local items = { { id = "zh-cn", label = t("lang_zh") }, { id = "en", label = t("lang_en") } }
    local current = app.i18n.lang
    M.picker(parent, app, t("language"), current == "zh-cn" and t("lang_zh") or t("lang_en"), items, current, function(code)
        local ok, err = settings.set("ui_language", code)
        if not ok then
            app:toast((err and err.message) or t("op_failed"), "danger")
            return
        end
        app.i18n, app.dirty = i18n.new(code), true
    end)
end

return M
