-- Keep device diagnostics separate from storage and destructive operations.
local lvgl = require("lvgl")
local system = require("system")
local ok_bm, bm = pcall(require, "board_manager")
local ok_st, storage = pcall(require, "storage")
local network = require("pages.wifi")
local W = require("ui.widgets")
local S = lvgl.SYMBOL
local floor = math.floor
local M = {}

local function fmt_kb(bytes)
    if type(bytes) ~= "number" then return "-" end
    if bytes >= 1024 * 1024 then return string.format("%.1f MB", bytes / (1024 * 1024)) end
    return string.format("%d KB", floor(bytes / 1024))
end

local function uptime(sec)
    sec = floor(tonumber(sec) or 0)
    return string.format("%02d:%02d:%02d", sec // 3600, sec // 60 % 60, sec % 60)
end

local function diagnostics(app, board)
    local ctx, t = app.ctx, app.i18n.t
    local page = W.scroll_page(app:open_modal(t("device_info")), ctx)
    local card = W.card(page, ctx, true)
    local info, mem, sta = system.info() or {}, system.memory() or {}, network.status()
    local chip, fw = info.chip or {}, info.firmware or {}
    local function field(name, value)
        value = tostring(value or "-")
        local gap = ctx.M.gap
        local inline = ctx.sub_font:measure(name) + ctx.font:measure(value) + gap <= ctx.M.inner_w - 2 * ctx.M.inset
        local row = lvgl.container(card, {
            w = "100%", h = "content",
            flex = { flow = inline and "row" or "column", main = "space_between", cross = inline and "center" or "start" },
        })
        lvgl.label(row, { text = name, w = not inline and "100%" or nil, style = ctx.st.sub })
        return lvgl.label(row, { text = value, w = not inline and "100%" or nil, style = ctx.st.text })
    end
    field(t("board"), board)
    field(t("chip"), chip.model)
    field(t("firmware"), fw.version)
    field(t("idf"), fw.idf)
    app.live_uptime_label = field(t("uptime"), uptime(info.uptime_s))
    if mem.internal then field(t("memory"), fmt_kb(mem.internal.free) .. " / " .. fmt_kb(mem.internal.total)) end
    if mem.psram then field("PSRAM", fmt_kb(mem.psram.free) .. " / " .. fmt_kb(mem.psram.total)) end
    field(t("network_ip"), sta.connected and sta.ip)
    if chip.mac then field(t("mac"), chip.mac) end
end

local function confirm(app, erase)
    local ctx, t = app.ctx, app.i18n.t
    local title = t(erase and "format_confirm_title" or "restart_confirm_title")
    local page = W.scroll_page(app:open_modal(t("system_actions")), ctx)
    local card = W.card(page, ctx, true)
    lvgl.label(card, { text = title, w = "100%", style = ctx.st.text })
    lvgl.label(card, { text = t(erase and "format_confirm_text" or "restart_confirm_text"), w = "100%", style = ctx.st.sub })
    W.button(page, ctx, t("cancel"), app.back)
    W.button(page, ctx, t(erase and "format_data" or "restart"), function()
        app:close_modal()
        local ok, err
        if erase then
            ok, err = storage.format_data()
        else
            ok, err = system.restart({ delay_ms = 1000, reason = "settings_app" })
        end
        if not ok then app:toast((err and err.message) or t("op_failed"), "danger") end
    end, erase and "danger" or "accent")
end

function M.render(parent, ctx, app)
    local m, t = ctx.M, app.i18n.t
    local page = W.scroll_page(parent, ctx)
    local info = system.info() or {}
    local board = ok_bm and bm.get_board_info and bm.get_board_info()
    local name = board and board.name or (info.chip or {}).model or "-"
    local version = (info.firmware or {}).version or "-"
    W.row(W.card(page, ctx, false), ctx, {
        title = name, subtitle = t("firmware") .. "  " .. version, h = m.row_h * 4 // 3,
        icon = S.INFO_CIRCLE, badge = not m.narrow and ctx.C.about or nil,
    })
    local sp = ok_st and storage.get_free_space and storage.get_free_space()
    if sp and type(sp.total) == "number" and sp.total > 0 then
        local used = sp.used or (sp.total - (sp.free or 0))
        local card = W.card(page, ctx, true)
        local wide = m.inner_w >= 310
        local line = wide and W.line(card, m.gap) or card
        local label = lvgl.label(line, { text = t("storage"), style = ctx.st.text })
        if wide then label:set_flex_grow(1) end
        lvgl.label(line, { text = fmt_kb(used) .. " / " .. fmt_kb(sp.total), w = not wide and "100%" or nil, style = ctx.st.sub })
        lvgl.bar(card, {
            w = "100%", h = m.slider_h // 2, min = 0, max = 100, value = floor(used / sp.total * 100),
            style = { main = ctx.st.bar_bg, indicator = ctx.st.bar_ind },
        })
    end
    W.row(W.card(page, ctx, false), ctx, {
        title = t("device_info"), arrow = true, on_click = function() diagnostics(app, name) end,
    })
    local erase = ok_st and storage.format_data
    if not system.restart and not erase then return end
    W.section_title(page, ctx, t("system_actions"))
    local inline = m.inner_w >= 380 and system.restart and erase
    local actions = inline and W.line(page, m.gap) or page
    local function action(label, icon, danger)
        local text = inline and icon .. "  " .. label or label
        local button = W.button(actions, ctx, text, function() confirm(app, danger) end, danger and "danger" or nil)
        if inline then button:set_flex_grow(1) end
        if m.narrow or inline then button:set_style({ font = ctx.sub_font }) end
    end
    if system.restart then action(t("restart"), S.POWER, false) end
    if erase then action(t("format_data"), S.TRASH, true) end
end

function M.tick(app)
    if app.live_uptime_label then
        local info = system.info()
        if info then app.live_uptime_label:set_text(uptime(info.uptime_s)) end
    end
end

return M
