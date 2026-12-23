-- LVGL rendering of the App Store for rectangular, rounded and round panels.
-- remount() rebuilds the shell on route/layout changes; sync() patches list rows,
-- detail and chrome in place so pkg updates never flash the whole screen.
local lvgl, image = require("lvgl"), require("image")
local floor, ceil, max, min = math.floor, math.ceil, math.max, math.min
local container, label = lvgl.container, lvgl.label

local S = lvgl.SYMBOL
local C = {
    bg = "#0b0e10", panel = "#121619", surface = "#1b2025", selected = "#202b27",
    text = "#f5f7f8", muted = "#929ba5", accent = "#43e98b", danger = "#ff5c65", line = "#2a3137"
}
local ICON_BACKGROUND = tonumber(C.surface:sub(2), 16)
local KIND_ICONS = { app = S.TH_LARGE, skill = S.PUZZLE_PIECE, account = S.USER_CIRCLE }
local PROGRESS_H = 3
local ROUND_HEAD_RATIO, ROUND_ACTION_RATIO = 0.5, 0.42
local ROUND_DOT, ROUND_DOT_STEP = 4, 9
local ROUND_SMALL_MAX_SIDE = 300
local ROUND_SMALL = { button_h = 34, tab_h = 34, row_h = 48, icon = 34, detail_icon = 44, row_title_y = 3, row_sub_y = 25 }
local WIDE_LIST_RATIO = 0.46
local BYTES_PER_KB = 1024
local OPAQUE = { bg_opa = 255 }
local MOTION_MS = 160

local PROFILE_KEYS = { "pad", "gap", "radius", "header_h", "status_h", "button_h", "tab_h", "text_h", "title_h", "row_h", "icon", "detail_icon", "row_title_y", "row_sub_y", "font", "title_font" }
local PROFILES = {
    wide    = { 16, 8, 7, 64, 30, 40, 38, 22, 36, 74, 50, 72, 9, 41, 18, 28 },
    compact = {  8, 8, 7, 48, 30, 40, 38, 22, 28, 66, 44, 58, 9, 36, 16, 21 },
    short   = {  6, 6, 6, 38, 22, 32, 30, 19, 24, 50, 36, 44, 5, 26, 14, 18 },
    xshort  = {  4, 4, 5, 30, 18, 26, 24, 15, 19, 40, 28, 34, 3, 20, 12, 15 },
    tiny    = {  4, 3, 4, 34, 20, 28, 26, 15, 18, 46, 30, 38, 4, 23, 11, 14 },
}

local View = {}
View.__index = View

local function metrics(frame, width, height)
    local round = frame.shape == "circle"
    local compact = round or width < 560 or height < 540
    local tiny = width < 180
    local xshort = compact and not round and not tiny and height < 220
    local short = compact and not round and not tiny and not xshort and height <= 260
    local base = PROFILES[tiny and "tiny" or xshort and "xshort" or short and "short" or compact and "compact" or "wide"]
    local m = { round = round, compact = compact, tiny = tiny, xshort = xshort, short = short, sidebar_w = compact and 0 or max(156, min(220, floor(width * 0.22))) }
    for i, k in ipairs(PROFILE_KEYS) do m[k] = base[i] end
    if round and min(width, height) < ROUND_SMALL_MAX_SIDE then
        for k, v in pairs(ROUND_SMALL) do m[k] = v end
    end
    return m
end

local function one_line(s) return (tostring(s or ""):gsub("%s+", " ")) end
local function with_icon(icon, text) return icon .. " " .. text end

local function set_status(slot, d)
    if not slot.status then return end
    local txt = one_line(d.status)
    if slot.text ~= txt then slot.text = txt; slot.status:set_text(txt) end
    if slot.tone ~= d.tone then slot.tone = d.tone; slot.status:set_style({ text_color = C[d.tone] }) end
end

local function set_bar(bar, progress, animate)
    if progress then
        local value = floor(min(1, progress) * 100)
        if animate then bar:set_value(value, true) else bar:set_value(value) end
        bar:set_flag("hidden", false)
    else
        bar:set_flag("hidden", true)
    end
end

function View.new(screen, frame, preview)
    local self = setmetatable({
        screen = screen, frame = frame, preview = preview,
        icons = {}, broken = {}, pending = {}, rows = {},
        mounted = false, route_gen = nil, body = nil,
    }, View)
    self.width, self.height = screen:get_size()
    local M = metrics(frame, self.width, self.height)
    self.M = M
    self.font = lvgl.font_load({ size = M.font, cache_size = 96 })
    self.title_font = lvgl.font_load({ size = M.title_font, cache_size = 48 })
    -- Device-code hero on the authorize panel; slightly larger than the page title.
    self.code_font = lvgl.font_load({ size = min(40, M.title_font + 12), cache_size = 32 })
    lvgl.set_default_font(self.font)
    local defs = {
        bg = { bg_color = C.bg }, panel = { bg_color = C.panel }, line = { bg_color = C.line },
        row = { bg_color = C.panel, border_width = 1, border_side = "bottom", border_color = C.line },
        row_sel = { bg_color = C.selected, border_width = 1, border_side = "bottom", border_color = C.line },
        icon = { bg_color = C.surface, radius = M.radius, clip_corner = true },
        btn = { bg_color = C.surface, text_color = C.text, radius = M.radius, pad = 0 },
        btn_accent = { bg_color = C.accent, text_color = C.bg, radius = M.radius, pad = 0 },
        btn_danger = { bg_color = C.danger, text_color = C.bg, radius = M.radius, pad = 0 },
        pressed = { opa = 190 }, flat = { radius = 0 }, center = { text_align = "center" }, title = { font = self.title_font },
        text = { text_color = C.text }, muted = { text_color = C.muted }, accent = { text_color = C.accent }, danger = { text_color = C.danger },
        bar_bg = { bg_color = C.surface, radius = 0, pad = 0 }, bar_tr = { bg_opa = 0, radius = 0, pad = 0 }, bar_fg = { bg_color = C.accent, radius = 0 },
    }
    self.st = {}
    for k, d in pairs(defs) do self.st[k] = lvgl.style(d) end
    screen:set_style({ bg_color = C.bg, pad = 0 })
    screen:set_flag("scrollable", false)
    screen:load()
    return self
end

function View:close()
    for key, frame in pairs(self.icons) do frame:release(); self.icons[key] = nil end
end

function View:fits(text, pixels, font) return pixels > 0 and (font or self.font):measure(text) <= pixels end

function View:label(parent, text, x, y, w, h, tone, large, single_line)
    local st = self.st
    local ts = st[tone or "text"]
    local opts = { text = text, x = x, y = y, w = w, h = h or self.M.text_h, style = large and { ts, st.title } or ts }
    if single_line ~= false then opts.long_mode = "dot" end
    return label(parent, opts)
end

function View:box(parent, x, y, w, h, style)
    return container(parent, { x = x, y = y, w = max(1, w), h = max(1, h), style = { style, OPAQUE } })
end

function View:bar(parent, bg, progress, x, y, w)
    local b = lvgl.bar(parent, { x = x, y = y, w = w or "100%", h = PROGRESS_H, min = 0, max = 100, value = 0, style = { main = bg, indicator = self.st.bar_fg } })
    set_bar(b, progress)
    return b
end

function View:fit(x, w, y, h)
    local fx, fw = self.frame:span(y, h)
    local left, right = max(x, fx), min(x + w, fx + fw)
    return left, max(0, right - left)
end

function View:button(parent, text, x, y, w, action, kind, h, extra)
    local st = self.st
    local base = kind == "accent" and st.btn_accent or kind == "danger" and st.btn_danger or st.btn
    local b = lvgl.button(parent, { text = text, unstyled = true, x = x, y = y, w = w, h = h or self.M.button_h, style = { main = extra and { base, extra } or base, pressed = st.pressed } })
    if action then b:on("clicked", action) end
    return b
end

function View:icon_button(parent, symbol, x, y, w, action, kind, h)
    return self:button(parent, symbol, x, y, w, action, kind, h, self.st.title)
end

function View:shape_mask(parent)
    local f = self.frame
    local r = f.radius
    if r <= 0 then return end
    local b = ceil(math.sqrt((f.ox + r) ^ 2 + (f.oy + r) ^ 2) - r) + 2
    container(parent, { x = f.ox - b, y = f.oy - b, w = f.rw + b * 2, h = f.rh + b * 2, style = { radius = ceil(r + b), border_width = b, border_color = "#000000" } })
end

function View:icon_frame(url, size)
    if type(url) ~= "string" or url == "" then return nil end
    local key = url .. "#" .. size
    if self.broken[key] then return nil end
    if self.icons[key] then return self.icons[key] end
    local path, err = self.model.icon_path(url)
    if not path then
        if not err or err.code ~= "pending" then self.broken[key] = true end
        return nil
    end
    local ok, frame = pcall(function()
        local source <close> = image.load_file(path)
        return image.transform(source, { width = size, height = size, format = image.RGB565, background = ICON_BACKGROUND })
    end)
    if not ok then print("[AppStore] icon: " .. tostring(frame)); self.broken[key] = true; return nil end
    self.icons[key] = frame
    return frame
end

function View:fill_icon(holder, entry, size)
    holder:clean()
    local frame = self:icon_frame(entry.icon_url, size)
    if frame then
        lvgl.image(holder, { x = 0, y = 0 }):set_pixels(frame)
    else
        label(holder, { text = KIND_ICONS[entry.kind] or S.TH_LARGE, align = "center", style = { self.st.muted, self.st.title } })
        if type(entry.icon_url) == "string" and entry.icon_url ~= "" and not self.broken[entry.icon_url .. "#" .. size] then
            self.pending[#self.pending + 1] = { holder = holder, url = entry.icon_url, size = size, entry = entry }
        end
    end
end

function View:icon(parent, entry, x, y, size)
    local holder = self:box(parent, x, y, size, size, self.st.icon)
    self:fill_icon(holder, entry, size)
    return holder
end

local function tab_name(tab) return tab.badge and (tab.text .. " " .. tab.badge) or tab.text end
local function tab_caption(tab) return with_icon(tab.icon, tab_name(tab)) end
local function tab_symbol(tab) return tab.badge and with_icon(tab.icon, tab.badge) or tab.icon end

function View:tab_captions(pixels)
    local captions
    for _, style in ipairs({ tab_caption, tab_name, tab_symbol }) do
        local fits = true
        captions = {}
        for index, tab in ipairs(self.model.tabs) do
            captions[index] = style(tab)
            fits = fits and self:fits(captions[index], pixels)
        end
        if fits then break end
    end
    return captions
end

function View:current_tab()
    for index, tab in ipairs(self.model.tabs) do if tab.id == self.model.tab then return index end end
    return 1
end

function View:shown_entry()
    if self.model.selected then return self.model.selected end
    return not self.M.compact and self.model.items[1] or nil
end

function View:make_section_row(list, entry, index, w)
    local M, st = self.M, self.st
    local row = container(list, {
        x = 0, y = (index - 1) * M.row_h, w = w, h = M.row_h,
        style = { main = { st.bg, OPAQUE } },
    })
    local title = self:label(row, one_line(entry.name), M.pad, floor((M.row_h - M.text_h) / 2), w - M.pad * 2, M.text_h, "muted")
    local slot = {
        entry = entry, row = row, title = title, title_text = one_line(entry.name),
        section = true, w = w, status = nil, text = "", tone = "muted",
    }
    self.rows[entry.key] = slot
    return slot
end

function View:make_row(list, entry, index, w, selected)
    if entry.state == "section" then return self:make_section_row(list, entry, index, w) end
    local M, actions, st = self.M, self.actions, self.st
    local text_x, text_w = M.gap * 2 + M.icon, max(1, w - M.gap * 3 - M.icon)
    local row = container(list, {
        x = 0, y = (index - 1) * M.row_h, w = w, h = M.row_h,
        style = { main = { selected and st.row_sel or st.row, OPAQUE }, pressed = st.pressed },
        on = { clicked = function() actions.select(entry) end }
    })
    local icon_holder = self:icon(row, entry, M.gap, floor((M.row_h - M.icon) / 2), M.icon)
    local title = self:label(row, one_line(entry.name), text_x, M.row_title_y, text_w, M.text_h, "text")
    local d = self.model.describe(entry)
    local status_text = one_line(d.status)
    local status = self:label(row, status_text, text_x, M.row_sub_y, text_w, M.text_h, d.tone)
    local slot = {
        entry = entry, row = row, icon_holder = icon_holder, title = title,
        title_text = one_line(entry.name), icon_url = entry.icon_url,
        status = status, text = status_text, tone = d.tone, selected = selected, w = w,
    }
    self.rows[entry.key] = slot
    return slot
end

function View:bind_row(slot, entry, index, w, selected)
    local M, actions, st = self.M, self.actions, self.st
    if slot.section or entry.state == "section" then
        slot.entry = entry
        slot.row:set_pos(0, (index - 1) * M.row_h)
        local name = one_line(entry.name)
        if slot.title_text ~= name then slot.title_text = name; slot.title:set_text(name) end
        return
    end
    slot.entry = entry
    slot.row:set_pos(0, (index - 1) * M.row_h)
    if slot.w ~= w then slot.row:set_size(w, M.row_h); slot.w = w end
    if slot.selected ~= selected then
        slot.selected = selected
        slot.row:remove_style(st.row)
        slot.row:remove_style(st.row_sel)
        slot.row:add_style(selected and st.row_sel or st.row)
    end
    slot.row:off("clicked")
    slot.row:on("clicked", function() actions.select(entry) end)
    local name = one_line(entry.name)
    if slot.title_text ~= name then slot.title_text = name; slot.title:set_text(name) end
    set_status(slot, self.model.describe(entry))
    if slot.icon_url ~= entry.icon_url then
        slot.icon_url = entry.icon_url
        self:fill_icon(slot.icon_holder, entry, M.icon)
    end
end

function View:clear_list_children()
    if self.list then self.list:clean() end
    self.rows, self.pending, self.footer_widget, self.empty_label = {}, {}, nil, nil
    self.footer_kind, self.footer_y = nil, nil
end

function View:render_list(parent, x, y, w, h, scroll_y)
    local M, model = self.M, self.model
    local list = container(parent, { x = x, y = y, w = max(1, w), h = max(1, h), scroll = { dir = "ver", scrollbar = "auto" } })
    self.list, self.list_w, self.list_h = list, w, h
    self:populate_list(scroll_y)
end

function View:populate_list(scroll_y)
    local M, model, st = self.M, self.model, self.st
    local w = self.list_w
    self:clear_list_children()
    if #model.items == 0 then
        self.empty_label = self:label(self.list, with_icon(S.BOX_OPEN, model.empty), M.pad, M.pad, w - M.pad * 2, M.text_h * 3, "muted", false, false)
        return
    end
    local shown = self:shown_entry()
    for index, entry in ipairs(model.items) do
        local selected = shown and shown.key == entry.key and not M.compact
        self:make_row(self.list, entry, index, w, selected)
    end
    self:render_footer()
    if scroll_y and scroll_y > 0 then self.list:scroll_to_y(scroll_y, false) end
end

function View:render_footer()
    local M, model, actions = self.M, self.model, self.actions
    local w = self.list_w
    local footer_y = #model.items * M.row_h + M.gap
    local kind = model.footer or "none"
    if self.footer_kind == kind and self.footer_widget and self.footer_y == footer_y then return end
    if self.footer_widget then
        self.footer_widget:delete()
        self.footer_widget = nil
    end
    self.footer_kind, self.footer_y = kind, footer_y
    if model.footer == "more" then
        self.footer_widget = self:button(self.list, with_icon(S.DOWN, model.t("load_more")), M.pad, footer_y, w - M.pad * 2, actions.more)
    elseif model.footer == "loading" then
        self.footer_widget = self:label(self.list, model.t("loading"), M.pad, footer_y, w - M.pad * 2, M.text_h, "muted")
    end
end

-- Incremental list sync: reuse rows by key, append/remove without screen:clean.
function View:sync_list()
    if not self.list then return end
    local M, model = self.M, self.model
    local w = self.list_w
    if #model.items == 0 then
        self:populate_list(nil)
        return
    end
    if self.empty_label then
        self:populate_list(nil)
        return
    end

    local shown = self:shown_entry()
    local keep = {}
    for index, entry in ipairs(model.items) do
        keep[entry.key] = true
        local selected = shown and shown.key == entry.key and not M.compact
        local slot = self.rows[entry.key]
        if slot then
            self:bind_row(slot, entry, index, w, selected)
        else
            self:make_row(self.list, entry, index, w, selected)
            local created = self.rows[entry.key]
            if created and created.row then
                created.row:set_style({ opa = 0 })
                created.row:animate({ prop = "opa", from = 0, to = 255, duration = MOTION_MS, easing = "ease_out" })
            end
        end
    end
    for key, slot in pairs(self.rows) do
        if not keep[key] then
            slot.row:delete()
            self.rows[key] = nil
        end
    end
    self:render_footer()
end

function View:meta_lines(entry, pixels)
    local t, lines, first = self.model.t, {}, {}
    if entry.version and entry.latest_version and entry.latest_version ~= entry.version then
        first[#first + 1] = t("version_update", entry.version, entry.latest_version)
    elseif entry.version or entry.latest_version then
        first[#first + 1] = t("version", entry.version or entry.latest_version)
    end
    if tonumber(entry.size) then first[#first + 1] = t("size", math.max(1, math.ceil(entry.size / BYTES_PER_KB))) end
    local joined = table.concat(first, "  ")
    if #first > 1 and not self:fits(joined, pixels) then table.move(first, 1, #first, 1, lines) elseif #first > 0 then lines[1] = joined end
    if entry.author then lines[#lines + 1] = t("by", entry.author) end
    return lines
end

function View:detail_action(parent, entry, x, y, w, h)
    local M, d, actions, t = self.M, self.model.describe(entry), self.actions, self.model.t
    h = h or M.button_h
    if d.cancel then self:button(parent, with_icon(S.CLOSE, t("cancel")), x, y, w, function() actions.cancel(entry) end, nil, h); return end
    if d.secondary then self:icon_button(parent, S.TRASH, x, y, h, function() actions.secondary(entry) end, "danger", h); x, w = x + h + M.gap, w - h - M.gap end
    if d.action then
        local caption, primary = with_icon(d.action_icon, d.action), function() actions.primary(entry) end
        if self:fits(caption, w - M.gap * 2) then self:button(parent, caption, x, y, w, primary, d.action_kind, h) else self:icon_button(parent, d.action_icon, x, y, w, primary, d.action_kind, h) end
    end
end

-- Device-code sign-in: code is the hero; URL and steps stay secondary.
function View:render_authorize_detail(parent, entry, x, y, w, h, ext_btn)
    local M, t, st = self.M, self.model.t, self.st
    local d = self.model.describe(entry)
    self.detail_host = { parent = parent, x = x, y = y, w = w, h = h, ext_btn = ext_btn, auth = true }
    local scroll_h = max(1, ext_btn and h or h - M.button_h - M.gap)
    local scroll = container(parent, {
        x = x, y = y, w = max(1, w), h = scroll_h,
        scroll = { dir = "ver", scrollbar = "auto" }, flex = { flow = "column", cross = "center" },
        style = { pad = M.pad, pad_row = M.gap }
    })
    local code = tostring(entry.user_code or "")
    local code_h = max(M.title_h + M.gap * 2, floor(self.code_font:measure(code)))
    local code_label = label(scroll, {
        text = code, w = "100%", h = code_h, long_mode = "clip",
        style = { st.accent, { font = self.code_font }, st.center }
    })
    local status_text = one_line(d.cancel and t("phase_authorize") or d.status)
    if status_text == code then status_text = t("phase_authorize") end
    local status = self:label(scroll, status_text, 0, 0, "100%", M.text_h, d.tone, false, true)
    status:set_style({ text_align = "center" })
    label(scroll, { text = t("login_approve"), w = "100%", h = "content", style = { st.muted, st.center } })
    if entry.verification_uri and entry.verification_uri ~= "" then
        label(scroll, {
            text = t("login_open") .. " " .. entry.verification_uri, w = "100%", h = "content",
            style = { st.text, st.center }
        })
    end
    local bar = self:bar(scroll, st.bar_bg, d.progress)
    self.detail = {
        entry = entry, status = status, text = status_text, tone = d.tone, bar = bar,
        auth = true, code_label = code_label, user_code = code,
    }
    if not ext_btn then
        self.detail_action_host = container(parent, { x = x, y = y + h - M.button_h, w = w, h = M.button_h })
        self:detail_action(self.detail_action_host, entry, M.pad, 0, w - M.pad * 2)
    end
end

function View:render_account_detail(parent, entry, x, y, w, h, ext_btn)
    if entry.user_code and entry.user_code ~= "" then
        return self:render_authorize_detail(parent, entry, x, y, w, h, ext_btn)
    end
    local M, st = self.M, self.st
    local d = self.model.describe(entry)
    self.detail_host = { parent = parent, x = x, y = y, w = w, h = h, ext_btn = ext_btn, auth = false }
    local scroll = container(parent, {
        x = x, y = y, w = max(1, w), h = max(1, ext_btn and h or h - M.button_h - M.gap),
        scroll = { dir = "ver", scrollbar = "auto" }, flex = { flow = "column", cross = "center" },
        style = { pad = M.pad, pad_row = M.gap }
    })
    local icon_wrap = container(scroll, { w = M.detail_icon, h = M.detail_icon })
    self:fill_icon(self:box(icon_wrap, 0, 0, M.detail_icon, M.detail_icon, st.icon), entry, M.detail_icon)
    local name = label(scroll, {
        text = one_line(entry.name), w = "100%", h = M.title_h, long_mode = "dot",
        style = { st.text, st.title, st.center }
    })
    local status_text = one_line(d.status)
    local status = label(scroll, {
        text = status_text, w = "100%", h = M.text_h, long_mode = "dot",
        style = { st[d.tone] or st.muted, st.center }
    })
    if entry.description and entry.description ~= "" then
        label(scroll, { text = entry.description, w = "100%", h = "content", style = { st.muted, st.center } })
    end
    local bar = self:bar(scroll, st.bar_bg, d.progress)
    self.detail = { entry = entry, status = status, text = status_text, tone = d.tone, bar = bar, name = name }
    if not ext_btn then
        self.detail_action_host = container(parent, { x = x, y = y + h - M.button_h, w = w, h = M.button_h })
        self:detail_action(self.detail_action_host, entry, M.pad, 0, w - M.pad * 2)
    end
end

function View:render_detail(parent, x, y, w, h, ext_btn)
    local entry = self:shown_entry()
    if not entry then return end
    if entry.state == "account" then
        return self:render_account_detail(parent, entry, x, y, w, h, ext_btn)
    end
    local M, t, st = self.M, self.model.t, self.st
    local d = self.model.describe(entry)
    self.detail_host = { parent = parent, x = x, y = y, w = w, h = h, ext_btn = ext_btn }
    local scroll = container(parent, {
        x = x, y = y, w = max(1, w), h = max(1, ext_btn and h or h - M.button_h - M.gap),
        scroll = { dir = "ver", scrollbar = "auto" }, flex = { flow = "column" }, style = { pad = M.pad, pad_row = M.gap }
    })
    local head = container(scroll, { w = "100%", h = "content", flex = { flow = "row", cross = "start" }, style = { pad_column = M.pad } })
    self:icon(head, entry, 0, 0, M.detail_icon)
    local info_w = max(1, w - M.pad * 3 - M.detail_icon)
    local info = container(head, { w = info_w, h = "content", flex = { flow = "column", grow = 1 }, style = { pad_row = 2 } })
    self:label(info, one_line(entry.name), 0, 0, "100%", M.title_h, "text", true)
    local status_text = one_line(d.status)
    local status = self:label(info, status_text, 0, 0, "100%", M.text_h, d.tone)
    if entry.state == "publish" then
        local kind_label = entry.kind == "skill" and self.model.t("kind_skill") or self.model.t("kind_app")
        self:label(info, kind_label, 0, 0, "100%", M.text_h, "muted")
    else
        for _, line in ipairs(self:meta_lines(entry, info_w)) do self:label(info, one_line(line), 0, 0, "100%", M.text_h, "muted") end
    end
    local bar = self:bar(scroll, st.bar_bg, d.progress)
    self.detail = { entry = entry, status = status, text = status_text, tone = d.tone, bar = bar, action_y = y + h - M.button_h }
    if entry.description and entry.description ~= "" then label(scroll, { text = entry.description, w = "100%", h = "content", style = st.muted }) end
    if type(entry.peripherals) == "table" and #entry.peripherals > 0 then
        label(scroll, { text = t("peripherals", table.concat(entry.peripherals, ", ")), w = "100%", h = "content", style = st.text })
    end
    if not ext_btn then
        self.detail_action_host = container(parent, { x = x, y = y + h - M.button_h, w = w, h = M.button_h })
        self:detail_action(self.detail_action_host, entry, M.pad, 0, w - M.pad * 2)
    end
end

function View:sync_detail()
    if not self.detail then return end
    local entry = self:shown_entry()
    if not entry or entry.key ~= self.detail.entry.key then return end
    -- Idle account ↔ authorize panel needs a full detail rebuild.
    local had_code = self.detail.user_code and self.detail.user_code ~= ""
    local has_code = entry.user_code and entry.user_code ~= ""
    if entry.state == "account" and had_code ~= has_code then
        self:remount(self.model, self.actions)
        return
    end
    self.detail.entry = entry
    local d = self.model.describe(entry)
    if self.detail.auth then
        local status_text = one_line(d.cancel and self.model.t("phase_authorize") or d.status)
        if entry.user_code and status_text == tostring(entry.user_code) then
            status_text = self.model.t("phase_authorize")
        end
        d = { status = status_text, tone = d.tone, progress = d.progress, cancel = d.cancel }
        if self.detail.code_label and entry.user_code and self.detail.user_code ~= entry.user_code then
            self.detail.user_code = tostring(entry.user_code)
            self.detail.code_label:set_text(self.detail.user_code)
        end
    end
    set_status(self.detail, d)
    set_bar(self.detail.bar, d.progress, true)
    local host = self.detail_host
    if host and not host.ext_btn and self.detail_action_host then
        self.detail_action_host:clean()
        self:detail_action(self.detail_action_host, entry, self.M.pad, 0, host.w - self.M.pad * 2)
    elseif host and host.ext_btn and self.round_action_host then
        self.round_action_host:clean()
        local M = self.M
        local size, gap, width = M.button_h, M.gap, self.width
        local cluster_w = size + gap + floor(width * ROUND_ACTION_RATIO)
        self:detail_action(self.round_action_host, entry, 0, 0, cluster_w - size - gap, size)
    end
end

function View:render_status(y, h, centered)
    local M, st = self.M, self.st
    local text_y = y + floor((h - M.text_h) / 2)
    local sx, sw = self:fit(0, self.width, text_y, M.text_h)
    local notice = one_line(self.model.notice)
    self.status = label(self.screen, {
        text = notice, x = sx + M.pad, y = text_y, w = max(1, sw - M.pad * 2), h = M.text_h, long_mode = "dot",
        style = centered and { st.muted, st.center } or st.muted
    })
    self.status_text = notice
    local px, pw = self:fit(0, self.width, y, PROGRESS_H)
    self.progress = self:bar(self.screen, st.bar_tr, self.model.progress, px, y, max(1, pw))
end

function View:sync_chrome()
    if self.status then
        local notice = one_line(self.model.notice)
        if self.status_text ~= notice then self.status_text = notice; self.status:set_text(notice) end
        set_bar(self.progress, self.model.progress, true)
    end
    if self.title_label and self.model.title then
        local title = one_line(self.model.title)
        if self.title_text ~= title then self.title_text = title; self.title_label:set_text(title) end
    end
end

function View:header_actions(parent, right, y)
    local M, actions = self.M, self.actions
    local size = M.button_h
    self:icon_button(parent, S.REFRESH, right - size, y, size, actions.refresh)
    self:button(parent, self.model.language_button, right - size * 2 - M.gap, y, size, actions.language)
    return size * 2 + M.gap
end

function View:fade_in(obj)
    if not obj then return end
    obj:set_style({ opa = 0 })
    obj:animate({ prop = "opa", from = 0, to = 255, duration = MOTION_MS, easing = "ease_out" })
end

function View:render_compact(scroll_y)
    local M, model, actions, st = self.M, self.model, self.actions, self.st
    local content_y, content_h = M.header_h, self.height - M.header_h - M.status_h
    local back_w = M.tiny and 28 or M.xshort and 36 or M.short and 44 or 54
    local action_y = floor((M.header_h - M.button_h) / 2)
    local hx, hw = self:fit(0, self.width, action_y, M.button_h)
    self:icon_button(self.screen, S.LEFT, hx + M.pad, action_y, back_w, actions.back)
    local right_w = self:header_actions(self.screen, hx + hw - M.pad, action_y)
    local title_x, title_w = hx + M.pad + back_w + M.gap, hw - back_w - right_w - M.pad * 2 - M.gap * 2
    if not M.tiny and title_w >= 20 then
        self.title_label = self:label(self.screen, one_line(model.title), title_x, floor((M.header_h - M.title_h) / 2), title_w, M.title_h, "text", true)
        self.title_text = one_line(model.title)
    end
    self:box(self.screen, 0, M.header_h - 1, self.width, 1, st.line)
    self.body = container(self.screen, { x = 0, y = content_y, w = self.width, h = content_h })
    if model.page == "detail" then
        local bx, bw = self:fit(0, self.width, content_y, content_h)
        self:render_detail(self.body, bx, 0, bw, content_h)
        self:fade_in(self.body)
        return
    end
    local tx, tw = self:fit(0, self.width, content_y, M.tab_h)
    local count = #model.tabs
    local tab_w = floor(tw / count)
    local captions, active = self:tab_captions(tab_w - M.gap), self:current_tab()
    for index, tab in ipairs(model.tabs) do
        local w = index == count and tw - tab_w * (count - 1) or tab_w
        self:button(self.body, captions[index], tx + (index - 1) * tab_w, 0, w, function() actions.tab(tab.id) end, index == active and "accent" or nil, M.tab_h, st.flat)
    end
    local list_y, list_h = M.tab_h, content_h - M.tab_h
    local lx, lw = self:fit(0, self.width, content_y + list_y, list_h)
    self:render_list(self.body, lx, list_y, lw, list_h, scroll_y)
    self:fade_in(self.body)
end

function View:render_round(scroll_y)
    local M, model, actions, st = self.M, self.model, self.actions, self.st
    local size, gap, width = M.button_h, M.gap, self.width
    local head_w = floor(width * ROUND_HEAD_RATIO)
    local head_y = self.frame:top_for(head_w, M.tab_h) or M.pad
    local entry = model.page == "detail" and self:shown_entry()
    if entry then
        label(self.screen, {
            text = one_line(model.title or entry.name), align = "top_mid", y = head_y + floor((M.tab_h - M.title_h) / 2),
            w = head_w, h = M.title_h, long_mode = "dot", style = { st.text, st.title, st.center }
        })
    else
        local active, count = self:current_tab(), #model.tabs
        local pill = self:button(self.screen, self:tab_captions(head_w - gap * 2)[active], floor((width - head_w) / 2), head_y, head_w,
            function() actions.tab(model.tabs[active % count + 1].id) end, nil, M.tab_h)
        local dots_x = floor((head_w - ROUND_DOT_STEP * (count - 1) - ROUND_DOT) / 2)
        for index = 1, count do
            self:box(pill, dots_x + (index - 1) * ROUND_DOT_STEP, M.tab_h - ROUND_DOT - 3, ROUND_DOT, ROUND_DOT, index == active and st.bar_fg or st.line)
        end
    end
    local cluster_w = entry and size + gap + floor(width * ROUND_ACTION_RATIO) or size * 3 + gap * 2
    local cluster_y = self.frame:bottom_for(cluster_w, size) or (self.height - size - M.pad)
    local cx = floor((width - cluster_w) / 2)
    self:icon_button(self.screen, S.LEFT, cx, cluster_y, size, actions.back)
    if entry then
        self.round_action_host = container(self.screen, { x = cx + size + gap, y = cluster_y, w = cluster_w - size - gap, h = size })
        self:detail_action(self.round_action_host, entry, 0, 0, cluster_w - size - gap, size)
    else
        self:button(self.screen, model.language_button, cx + size + gap, cluster_y, size, actions.language)
        self:icon_button(self.screen, S.REFRESH, cx + (size + gap) * 2, cluster_y, size, actions.refresh)
    end
    local g2, status_h = floor(gap / 2), M.text_h + PROGRESS_H * 2
    local status_y = cluster_y - g2 - status_h
    self:render_status(status_y, status_h, true)
    local body_y = head_y + M.tab_h + g2
    local body_h = status_y - g2 - body_y
    local bx, bw = self:fit(0, width, body_y, body_h)
    self.body = container(self.screen, { x = 0, y = body_y, w = width, h = body_h })
    if entry then self:render_detail(self.body, bx, 0, bw, body_h, true) else self:render_list(self.body, bx, 0, bw, body_h, scroll_y) end
    self:fade_in(self.body)
end

function View:render_wide(scroll_y)
    local M, model, actions, st = self.M, self.model, self.actions, self.st
    local content_y, content_h = M.header_h, self.height - M.header_h - M.status_h
    local header = self:box(self.screen, 0, 0, self.width, M.header_h, st.bg)
    local action_y = floor((M.header_h - M.button_h) / 2)
    local hx, hw = self:fit(0, self.width, action_y, M.button_h)
    self:icon_button(header, S.LEFT, hx + M.pad, action_y, M.button_h, actions.back)
    local brand_x = hx + M.pad + M.button_h + M.gap
    self:label(header, model.t("app_store"), brand_x, floor((M.header_h - M.text_h) / 2), M.sidebar_w - brand_x - M.gap, M.text_h, "text")
    self:box(header, M.sidebar_w - 1, 0, 1, M.header_h, st.line)
    local right_w = self:header_actions(header, hx + hw - M.pad, action_y)
    local title_w = hx + hw - M.sidebar_w - M.pad * 3 - right_w
    self.title_label = self:label(header, one_line(model.title), M.sidebar_w + M.pad, floor((M.header_h - M.title_h) / 2), title_w, M.title_h, "text", true)
    self.title_text = one_line(model.title)
    self:box(self.screen, 0, M.header_h - 1, self.width, 1, st.line)
    local sidebar = self:box(self.screen, 0, content_y, M.sidebar_w, content_h, st.panel)
    local active, y = self:current_tab(), M.pad
    for index, tab in ipairs(model.tabs) do
        local sx, sw = self:fit(0, M.sidebar_w, content_y + y, M.button_h)
        self:button(sidebar, tab_caption(tab), sx + M.pad, y, sw - M.pad * 2, function() actions.tab(tab.id) end, index == active and "accent" or nil)
        y = y + M.button_h + M.gap
    end
    self:box(self.screen, M.sidebar_w - 1, content_y, 1, content_h, st.line)
    local x, w = self:fit(M.sidebar_w, self.width - M.sidebar_w, content_y, content_h)
    local list_w = floor(w * WIDE_LIST_RATIO)
    self.body = container(self.screen, { x = x, y = content_y, w = w, h = content_h })
    self:render_list(self.body, 0, 0, list_w, content_h, scroll_y)
    self:box(self.body, list_w, 0, 1, content_h, st.line)
    self:render_detail(self.body, list_w + 1, 0, w - list_w - 1, content_h)
    self:fade_in(self.body)
end

-- Full shell rebuild; only for route/layout/language changes.
function View:remount(model, actions)
    local scroll_y
    if self.list and self.mounted and self.route_gen == model.route_gen and self.tab == model.tab and self.page == model.page then
        local _, sy = self.list:get_scroll()
        scroll_y = sy
    end
    self.screen:clean()
    self.model, self.actions = model, actions
    self.tab, self.page, self.route_gen = model.tab, model.page, model.route_gen
    self.rows, self.pending, self.list, self.detail, self.status, self.progress = {}, {}, nil, nil, nil, nil
    self.body, self.title_label, self.detail_host, self.detail_action_host, self.round_action_host = nil, nil, nil, nil, nil
    self.footer_widget, self.empty_label, self.title_text = nil, nil, nil
    if self.M.round then
        self:render_round(scroll_y)
    else
        if self.M.compact then self:render_compact(scroll_y) else self:render_wide(scroll_y) end
        local status_y = self.height - self.M.status_h
        self:box(self.screen, 0, status_y, self.width, self.M.status_h, self.st.bg)
        self:box(self.screen, 0, status_y, self.width, 1, self.st.line)
        self:render_status(status_y, self.M.status_h, false)
    end
    if self.preview then self:shape_mask(self.screen) end
    self.mounted = true
end

function View:update_icons()
    for i = #self.pending, 1, -1 do
        local slot = self.pending[i]
        local frame = self:icon_frame(slot.url, slot.size)
        if frame then
            slot.holder:clean()
            lvgl.image(slot.holder, { x = 0, y = 0 }):set_pixels(frame)
            table.remove(self.pending, i)
        elseif self.broken[slot.url .. "#" .. slot.size] then
            table.remove(self.pending, i)
        end
    end
end

-- Patch visible widgets from an updated model without destroying the shell.
function View:sync(model, hint)
    if not self.mounted then
        self:remount(model, self.actions)
        return
    end
    self.model = model
    if hint.remount or self.route_gen ~= model.route_gen then
        self:remount(model, self.actions)
        return
    end
    if hint.chrome then self:sync_chrome() end
    if hint.list and self.list then
        self:sync_list()
    elseif hint.rows then
        for _, row in pairs(self.rows) do
            set_status(row, self.model.describe(row.entry))
        end
    end
    if hint.detail and self.detail then self:sync_detail() end
    self:update_icons()
end

-- Apply session hints: remount on route change, otherwise sync in place.
function View:apply(model, actions, hint)
    hint = hint or { remount = true }
    self.actions = actions
    if hint.quit then return end
    if not self.mounted or hint.remount then
        self:remount(model, actions)
        return
    end
    self:sync(model, hint)
end

return View
