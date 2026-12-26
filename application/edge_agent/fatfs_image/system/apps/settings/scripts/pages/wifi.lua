-- Current link, nearby networks and password entry.
local lvgl = require("lvgl")
local ok_wifi, wifi = pcall(require, "wifi")
local W = require("ui.widgets")
local S = lvgl.SYMBOL
local M = {}

function M.available()
    return ok_wifi and wifi.status ~= nil
end

function M.status()
    local status = M.available() and wifi.status()
    return status and status.sta or {}
end

function M.watch()
    if ok_wifi and wifi.watch then return wifi.watch() end
end

function M.format_wifi_error(t, err)
    if not err then return t("op_failed") end
    if err.code == "auth_failed" then return t("auth_failed") end
    if err.code == "not_found" then return t("not_found") end
    if err.code == "timeout" then return t("timeout") end
    if err.code == "busy" then return t("op_busy") end
    return err.message or t("op_failed")
end

-- Fewer columns keep keys usable when the default twelve-key row would be clipped.
local function narrow_keyboard(kb, mode_button)
    local alphabets = { "abcdefghijklmnopqrstuvwxyz", "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "1234567890!@#$%^&*()-_=+[]{};:'\",.<>/?\\|`~" }
    local names = { "ABC", "123", "abc" }
    for i, chars in ipairs(alphabets) do
        local map = {}
        local columns = i == 3 and 8 or 6
        for j = 1, #chars do
            if j > 1 and (j - 1) % columns == 0 then map[#map + 1] = "\n" end
            map[#map + 1] = chars:sub(j, j)
        end
        for _, key in ipairs({ " ", S.BACKSPACE, S.OK }) do map[#map + 1] = key end
        kb:set_map("user_" .. i, map)
    end
    local mode = 1
    kb:set_mode("user_1")
    mode_button:on("clicked", function()
        mode = mode % #names + 1
        mode_button:set_text(names[mode])
        kb:set_mode("user_" .. mode)
    end)
end

local function password(app, ssid)
    local ctx, t = app.ctx, app.i18n.t
    local m, c = ctx.M, ctx.C
    local body = app:open_modal(ssid)
    local w = (m.round and m.w or m.width) - 2 * m.pad
    local h = m.h - m.header_h - m.pad
    local narrow = w < 210
    local top = h >= 320 and m.row_h * 2 // 3 or 0
    if top > 0 then
        lvgl.label(body, { text = t("enter_password"), x = m.pad + m.inset, style = ctx.st.sub })
    end
    local row = W.line(body, m.gap, m.btn_h)
    row:set_size(w, m.btn_h)
    row:set_pos(m.pad, top)
    local ta = lvgl.textarea(row, {
        w = 1, h = m.btn_h, one_line = true, password = true, max_length = 63,
        placeholder = narrow and "" or t("password_placeholder"),
        style = { main = { bg_color = c.panel, text_color = c.text, border_color = c.accent, border_width = 1,
                           radius = m.radius // 2, pad = m.gap // 2, font = ctx.sub_font },
                  cursor = { border_color = c.accent } },
    })
    ta:set_flex_grow(1)
    local eye
    eye = W.button(row, ctx, S.EYE_OPEN, function()
        local hidden = not ta:get_password_mode()
        ta:set_password_mode(hidden)
        eye:set_text(hidden and S.EYE_OPEN or S.EYE_CLOSE)
    end, nil, m.btn_h)
    local function submit()
        if not ta:is_valid() then return end
        local pwd = ta:get_text()
        if #pwd < 8 or #pwd > 63 then
            app:toast(t("password_placeholder"), "warn")
            return
        end
        app:start_wifi_connect(ssid, pwd)
    end
    local mode_button
    if narrow then
        mode_button = W.button(row, ctx, "ABC", nil, "accent", m.btn_h + m.gap)
        mode_button:set_style({ font = ctx.sub_font })
    else
        W.button(row, ctx, t("connect"), submit, "accent", ctx.font:measure(t("connect")) + 2 * m.gap)
    end
    -- The parent already excludes both arcs on circular panels.
    local kb_y = top + m.btn_h + m.gap
    local gap = math.max(1, m.gap // 3)
    local kb = lvgl.keyboard(body, {
        align = "top_left", x = m.pad, y = kb_y, w = w, h = h - kb_y, mode = "text_lower", textarea = ta,
        popovers = false,
        style = {
            main = { bg_color = c.panel, pad = gap, pad_column = gap, pad_row = gap, radius = m.radius, border_width = 0 },
            items = { bg_color = c.mono and c.bg or c.surface, text_color = c.text, font = ctx.sub_font,
                      radius = gap * 2, pad = 0, shadow_width = 0, border_width = c.mono and 1 or 0, border_color = c.text },
            ["items:pressed"] = { bg_color = c.wifi, text_color = c.white },
        },
    })
    if narrow then narrow_keyboard(kb, mode_button) end
    kb:on("ready", submit)
    kb:on("cancel", app.back)
end

function M.render(parent, ctx, app)
    local t, m = app.i18n.t, ctx.M
    local page = W.scroll_page(parent, ctx)
    local sta = M.status()
    local row_h = math.max(m.row_h, (m.font + m.sub_font) * 3 // 2 + m.sub_font // 2)
    if sta.connected or sta.configured then
        local card = W.card(page, ctx, false)
        local status = t(sta.connected and "connected" or "not_connected")
        local detail = sta.connected and sta.ip or status
        local pill = sta.connected and m.inner_w >= 320
        if sta.connected and sta.ip and not pill then
            -- Keep the whole IP address readable when the status and address cannot share a line.
            local full = status .. " · " .. sta.ip
            local lead = m.narrow and 0 or m.badge + m.gap
            detail = ctx.sub_font:measure(full) <= m.inner_w - 2 * m.inset - lead and full or S.OK .. " " .. sta.ip
        end
        W.row(card, ctx, {
            title = sta.ssid or "-", subtitle = detail, status = pill and status or nil,
            icon = not m.narrow and S.WIFI or nil, badge = not m.narrow and ctx.C.wifi or nil,
            h = math.max(m.row_h * 4 // 3, row_h),
        })
        if sta.rssi or sta.auth_mode then
            local meta = (sta.rssi and sta.rssi .. " dBm" or "") .. (sta.auth_mode and " · " .. sta.auth_mode or "")
            lvgl.label(card, { text = meta, w = "100%", style = { ctx.st.sub, { pad_left = m.inset, pad_bottom = m.gap } } })
        end
    end
    W.section_title(page, ctx, app.wifi_scanning and t("scanning") or t("nearby_networks"))
    local nearby = {}
    for _, net in ipairs(app.wifi_networks) do
        if not sta.connected or net.ssid ~= sta.ssid then nearby[#nearby + 1] = net end
    end
    if #nearby == 0 then
        if not app.wifi_scanning then
            lvgl.label(W.card(page, ctx, true), { text = t("no_networks"), w = "100%", style = ctx.st.sub })
        end
        return
    end
    local card = W.card(page, ctx, false)
    for i, net in ipairs(nearby) do
        local auth = net.auth_mode
        local locked = auth ~= "open" and auth ~= "none" and auth ~= ""
        W.row(card, ctx, {
            title = net.ssid, icon = not m.narrow and S.WIFI or nil, locked = locked, arrow = not m.narrow,
            subtitle = (net.rssi or "?") .. " dBm · " .. (locked and (auth or "") or t("wifi_open")),
            h = row_h, separator = i < #nearby,
            on_click = function()
                if locked then password(app, net.ssid) else app:start_wifi_connect(net.ssid, "") end
            end,
        })
    end
end

return M
