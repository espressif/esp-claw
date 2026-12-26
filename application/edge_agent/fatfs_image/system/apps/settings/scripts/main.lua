-- Settings owns one screen; sheets and transient notifications live above page redraws.
local lvgl = require("lvgl")
local thread = require("thread")
local time = require("time")
local system = require("system")
local settings = require("settings")
local wait = require("wait")
local i18n = require("i18n")
local theme = require("ui.theme")
local W = require("ui.widgets")
local network = require("pages.wifi")
local sound = require("pages.sound")
local S = lvgl.SYMBOL
local launch = args or {}
local TOAST_MS = 2500

-- Resolve the worker relative to the entry script under both SYSTEM and DATA roots.
local worker_path = debug.getinfo(1, "S").source:gsub("^@", ""):gsub("[^/]+$", "wifi_worker.lua")
local function categories()
    local list = {}
    local function add(id, icon, page)
        if not page.available or page.available() then
            list[#list + 1] = { id = id, icon = icon, page = page }
        end
    end
    add("wifi", S.WIFI, network)
    add("display", S.SUN, require("pages.display"))
    add("sound", S.VOLUME_MAX, sound)
    add("time_lang", S.CLOCK, require("pages.time_lang"))
    add("about", S.INFO_CIRCLE, require("pages.about"))
    return list
end

local function summary(app, id)
    if id == "wifi" then
        local sta = app.wifi_sta
        if sta.connected == nil then return "-" end
        if sta.connected and app.ctx.M.split and sta.ssid then return sta.ssid end
        return app.i18n.t(sta.connected and "connected" or "not_connected")
    elseif id == "display" and system.backlight then
        local info = system.backlight.info()
        if info and info.dimmable and info.brightness then return info.brightness .. "%" end
    elseif id == "sound" then
        return sound.summary()
    elseif id == "time_lang" then
        return app.i18n.lang == "zh-cn" and app.i18n.t("lang_zh") or "English"
    elseif id == "about" then
        local info = system.info()
        return info and info.firmware and info.firmware.version or ""
    end
    return ""
end

-- Three slots sit between the arcs. Expand only the row nearest the center while scrolling.
local function round_navigation(parent, app)
    local ctx, t = app.ctx, app.i18n.t
    local m, frame = ctx.M, ctx.frame
    local top = frame.rh // 5
    -- Reserve the lower arc for navigation before sizing the three rows.
    local footer_w = 3 * m.btn_h + 2 * m.gap
    local footer_y = (frame:bottom_for(footer_w, m.btn_h) or frame.oy + frame.rh - m.btn_h) - m.gap
    local list_end = math.min(frame.rh - top, footer_y - frame.oy - m.gap)
    local h = (list_end - top - 2 * m.gap) // 3
    local stride = h + m.gap
    local width = frame.rw * 84 // 100
    local extra = width - m.safe_w
    lvgl.label(parent, { text = t("app_title"), align = "top_mid", y = frame.oy + top // 3, style = ctx.st.title })
    local list = lvgl.container(parent, {
        y = frame.oy + top, align = "top_mid", w = width, h = 3 * h + 2 * m.gap,
        style = { pad_row = m.gap }, flex = { flow = "column", cross = "center", track = "center" },
        scroll = { dir = "ver", scrollbar = "off", snap_y = "start" },
    })
    local cards = {}
    for i, cat in ipairs(app.categories) do
        local card = W.card(list, ctx, false)
        card:set_style({ radius = h // 2 })
        W.row(card, ctx, {
            h = h, icon = cat.icon, badge = ctx.C[cat.id], title = t(cat.id),
            value = summary(app, cat.id), hide_partial = true, arrow = true,
            on_click = function() app:select(cat) end,
        })
        cards[i] = card
    end
    W.button(parent, ctx, S.LEFT, app.exit, nil, m.btn_h):set_pos((m.width - footer_w) // 2, footer_y)
    local hint = lvgl.label(parent, { text = S.ANGLE_DOWN, align = "top_mid", y = footer_y, h = m.btn_h, style = ctx.st.title })
    local function curve()
        local _, y = list:get_scroll()
        for i, card in ipairs(cards) do
            local distance = math.min(stride, math.abs((i - 2) * stride - y))
            card:set_width(width - extra * distance // stride)
        end
        hint:set_flag("hidden", y >= (#cards - 3) * stride)
    end
    list:update_layout()
    list:scroll_to_y(app.nav_scroll, false)
    curve()
    list:on("scroll", curve)
    app.nav_list = list
end

local function navigation(parent, app)
    local ctx, t = app.ctx, app.i18n.t
    local m, c = ctx.M, ctx.C
    if m.round then return round_navigation(parent, app) end
    local side = m.split
    local width = side and m.sidebar_w or m.w
    local container = lvgl.container(parent, {
        x = side and 0 or m.x, y = m.y, w = width, h = m.h,
        style = { bg_color = side and c.sidebar or c.bg },
    })
    W.header(container, ctx, { title = t("app_title"), home = true, w = width, on_back = app.exit })
    local pad = side and m.gap or m.pad
    local gap = side and m.gap // 2 or 0
    local list = lvgl.container(container, {
        y = m.header_h, w = width, h = m.h - m.header_h,
        style = { pad_left = pad, pad_right = pad, pad_bottom = pad, pad_row = gap },
        flex = { flow = "column", cross = "center" }, scroll = { dir = "ver", scrollbar = "off" },
    })
    local card = side and list or W.card(list, ctx, false)
    local row_h = m.row_h + gap
    if not side then
        -- Use spare height for larger touch targets, but allow short screens to scroll.
        local available = m.h - m.header_h - pad
        row_h = math.max(m.row_h, math.min(m.row_h + m.gap, available // #app.categories))
    end
    for i, cat in ipairs(app.categories) do
        local value = not m.narrow and summary(app, cat.id) or nil
        local label = W.row(card, ctx, {
            icon = cat.icon, badge = c[cat.id], title = t(cat.id), compact = m.narrow and app.i18n.lang == "en",
            subtitle = side and value or nil, value = not side and value or nil,
            h = row_h, inset = side and gap * 2 or m.inset,
            separator = not side and i < #app.categories, active = side and app.current == cat,
            arrow = not side, on_click = function() app:select(cat) end,
        })
        if side then app.sidebar_rows[cat.id] = label end
    end
    list:update_layout()
    list:scroll_to_y(app.nav_scroll, false)
    app.nav_list = list
end

local function paint(app)
    local ctx, current, t = app.ctx, app.current, app.i18n.t
    local m = ctx.M
    if app.nav_list then
        local _, y = app.nav_list:get_scroll()
        app.nav_scroll, app.nav_list = math.max(0, y), nil
    end
    app.sidebar_rows, app.live_clock_label, app.live_date_label = {}, nil, nil
    app.content:clean()
    if m.split or not current then navigation(app.content, app) end
    if current then
        local panel = lvgl.container(app.content, { x = m.x, y = m.y, w = m.w, h = m.h })
        local wifi = current.id == "wifi"
        W.header(panel, ctx, {
            title = t(current.id), on_back = not m.split and app.back or nil,
            right_text = wifi and not app.wifi_scanning and t("scan") or nil,
            right_spinner = wifi and app.wifi_scanning,
            on_right = function() app:start_wifi_scan() end,
        })
        local body = lvgl.container(panel, { y = m.header_h, w = m.w, h = m.h - m.header_h })
        current.page.render(body, ctx, app)
    end
    if app.navigating and not m.split then W.enter(app.content, ctx, not current) end
    app.navigating, app.dirty = false, false
end

local function run()
    local colors = theme.palette()
    lvgl.init({ bg_color = colors.bg })
    local screen = lvgl.create_screen()
    local width, height = screen:get_size()
    local ctx = theme.create(width, height, launch.shape and launch or nil, colors)
    local m = ctx.M
    screen:add_style(ctx.st.bg)
    screen:set_flag("scrollable", false)

    local top = lvgl.layer_top()
    local app = {
        ctx = ctx, categories = categories(), i18n = i18n.new(settings.get("ui_language")),
        content = lvgl.container(screen, { w = width, h = height }),
        nav_scroll = 0, wifi_sta = {}, wifi_networks = {}, sidebar_rows = {},
    }
    local worker, status_pending = nil, network.available()

    function app:toast(msg, tone)
        if self.toast_obj then self.toast_obj:delete() end
        self.toast_obj = lvgl.label(top, {
            text = tostring(msg), long_mode = "wrap", align = "bottom_mid", y = -math.max(m.gap, m.safe_y),
            w = math.min(m.safe_w, 420), style = { ctx.st.sub, { bg_color = colors.panel, text_align = "center",
                text_color = colors[tone or "accent"], radius = m.radius, pad = m.gap, border_width = 1, border_color = colors.border } },
        })
        self.toast_start = time.millis()
    end

    function app:refresh_summary()
        for id, label in pairs(self.sidebar_rows) do
            label:set_text(summary(self, id))
        end
    end

    function app:close_modal()
        if not self.modal then return end
        self.live_uptime_label = nil
        self.modal:delete()
        self.modal = nil
    end

    function app:open_modal(title)
        self:close_modal()
        -- Keep forms on the inspectable screen. Only notifications need the persistent top layer.
        local overlay = lvgl.container(screen, { w = width, h = height, style = { bg_color = colors.bg }, flags = { clickable = true } })
        self.modal = overlay
        local x, w = m.round and m.x or 0, m.round and m.w or width
        W.header(overlay, ctx, { title = title, x = x, y = m.y, w = w, on_back = self.back })
        local body = lvgl.container(overlay, { x = x, y = m.y + m.header_h, w = w, h = m.h - m.header_h })
        W.enter(body, ctx)
        return body
    end

    function app:select(cat)
        if self.current == cat or self.modal then return end
        self.current, self.dirty, self.navigating = cat, true, true
        if cat and cat.id == "wifi" and #self.wifi_networks == 0 and (not worker or worker.action == "status") then
            self:start_wifi_scan()
        end
    end

    -- Only the back button on the main page exits; swipes stay within Settings.
    function app.exit()
        app.exiting = true
    end

    function app.back()
        if app.modal then app:close_modal()
        elseif not m.split then app:select(nil) end
    end
    screen:on("gesture", function(ev)
        if not app.modal and ev.gesture_dir == "right" then app.back() end
    end)

    -- Serialize driver requests, including link status, outside the UI job.
    local function start_worker(request)
        if worker then
            app:toast(app.i18n.t("op_busy"), "warn")
            return false
        end
        local job, err = thread.start(worker_path, request, { watch = true })
        if not job then
            app:toast((err and err.message) or app.i18n.t("op_failed"), "danger")
            return false
        end
        worker = { watch = job.watch, action = request.action }
        return true
    end

    function app:start_wifi_scan()
        if worker and worker.action == "connect" then
            self:toast(self.i18n.t("op_busy"), "warn")
            return
        end
        if not worker then status_pending = true end
        self.wifi_scanning, self.dirty = true, true
    end

    function app:start_wifi_connect(ssid, password)
        if start_worker({ action = "connect", ssid = ssid, password = password }) then
            self:close_modal()
            self:toast(self.i18n.t("connecting"))
        end
    end

    -- Fetch the link before scanning and coalesce link events while the driver is busy.
    local function dispatch_wifi()
        if worker then return end
        if status_pending then
            status_pending = false
            if start_worker({ action = "status" }) then return end
        end
        if app.wifi_scanning and not start_worker({ action = "scan", limit = 20 }) then
            app.wifi_scanning = false
            if app.current and app.current.id == "wifi" then paint(app) end
        end
    end

    local function finish_worker()
        local watch, action = worker.watch, worker.action
        local status = watch:result()
        pcall(function() watch:close() end)
        worker = nil
        if action == "scan" then
            app.wifi_scanning = false
            if app.current and app.current.id == "wifi" then app.dirty = true end
        elseif action == "connect" then
            status_pending = true
        end
        local result = status and status.status == "done" and status.value
        if not result or not result.ok then
            app:toast(network.format_wifi_error(app.i18n.t, (result and result.err) or (status and status.error)), "danger")
        elseif action == "status" then
            app.wifi_sta = result.sta
            if not app.current or app.current.id == "wifi" then
                app.dirty = true
            elseif app.sidebar_rows.wifi then
                app.sidebar_rows.wifi:set_text(summary(app, "wifi"))
            end
        elseif action == "scan" then
            app.wifi_networks = result.networks or {}
        else
            app:toast(app.i18n.t("connected") .. ": " .. (result.ssid or ""), "success")
        end
    end

    if m.split then app:select(app.categories[1]) end
    paint(app)
    screen:load()
    local events = lvgl.events()
    local wifi_watch <close> = network.watch()
    local ticker = time.periodic(1000)
    while true do
        if app.dirty then paint(app) end
        dispatch_wifi()
        local sources = { events, ticker }
        if wifi_watch then sources[#sources + 1] = wifi_watch end
        if worker then sources[#sources + 1] = worker.watch end
        local ready = wait.any(sources)
        if ready[events] then
            lvgl.process_events(0, 8)
            if app.exiting then return end
        end
        if wifi_watch and ready[wifi_watch] then
            while wifi_watch:take() do end
            status_pending = true
        end
        if worker and ready[worker.watch] then finish_worker() end
        if ready[ticker] then
            ticker:reset()
            if app.toast_obj and time.elapsed_ms(app.toast_start) >= TOAST_MS then
                app.toast_obj:delete()
                app.toast_obj = nil
            end
            local page = app.current and app.current.page
            if page and page.tick then page.tick(app) end
        end
    end
end

local ok, err = xpcall(run, debug.traceback)
lvgl.deinit()
if not ok then error(err) end
