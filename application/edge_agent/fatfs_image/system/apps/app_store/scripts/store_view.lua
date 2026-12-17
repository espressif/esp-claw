-- LVGL rendering of the App Store for rectangular, rounded and round panels.
-- The view owns widgets, shared styles and decoded icons; every decision comes from the model built by app_store.lua.
local lvgl, image = require("lvgl"), require("image")
local floor, ceil, max, min = math.floor, math.ceil, math.max, math.min
local container, label = lvgl.container, lvgl.label

local S = lvgl.SYMBOL
local C = {
    bg = "#0b0e10", panel = "#121619", surface = "#1b2025", selected = "#202b27",
    text = "#f5f7f8", muted = "#929ba5", accent = "#43e98b", danger = "#ff5c65", line = "#2a3137"
}
local KIND_ICONS = { app = S.TH_LARGE, skill = S.PUZZLE_PIECE, account = S.USER_CIRCLE }
local PROGRESS_H = 3
local ROUND_HEAD_RATIO, ROUND_ACTION_RATIO = 0.5, 0.42
local ROUND_DOT, ROUND_DOT_STEP = 4, 9
-- Round panels below this side length shrink rows so the narrow body still shows two of them.
local ROUND_SMALL_MAX_SIDE = 300
local ROUND_SMALL = { button_h = 34, tab_h = 34, row_h = 48, icon = 34, detail_icon = 44, row_title_y = 3, row_sub_y = 25 }
local WIDE_LIST_RATIO = 0.46
local BYTES_PER_KB = 1024
-- Override lvgl.container's local bg_opa=0 when applying shared background styles.
local OPAQUE = { bg_opa = 255 }

local PROFILE_KEYS = { "pad", "gap", "radius", "header_h", "status_h", "button_h", "tab_h", "text_h", "title_h", "row_h", "icon", "detail_icon", "row_title_y", "row_sub_y", "font", "title_font" }
local PROFILES = {
    wide    = { 16, 8, 7, 64, 30, 40, 38, 22, 36, 74, 50, 72, 9, 41, 18, 28 },
    compact = {  8, 8, 7, 48, 30, 40, 38, 22, 28, 66, 44, 58, 9, 36, 16, 21 },
    -- Short panels (e.g. 320x240) trade padding for 3 full list rows and visible detail text.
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
    local txt = one_line(d.status)
    if slot.text ~= txt then slot.text = txt; slot.status:set_text(txt) end
    if slot.tone ~= d.tone then slot.tone = d.tone; slot.status:set_style({ text_color = C[d.tone] }) end
end

local function set_bar(bar, progress)
    if progress then bar:set_value(floor(min(1, progress) * 100)); bar:set_flag("hidden", false) else bar:set_flag("hidden", true) end
end

function View.new(screen, frame, preview)
    local self = setmetatable({ screen = screen, frame = frame, preview = preview, icons = {}, broken = {}, pending = {}, rows = {} }, View)
    self.width, self.height = screen:get_size()
    local M = metrics(frame, self.width, self.height)
    self.M = M
    self.font = lvgl.font_load({ size = M.font, cache_size = 96 })
    self.title_font = lvgl.font_load({ size = M.title_font, cache_size = 48 })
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

-- Releases decoded icons; widgets and styles go away with lvgl.deinit().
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

-- Intersects [x, x + w) with the part of the band [y, y + h) the panel can show.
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

-- Covers everything outside the outline with a thick rounded border so other panels can be previewed.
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
        return image.resize(source, { width = size, height = size, format = image.RGB565 })
    end)
    if not ok then print("[AppStore] icon: " .. tostring(frame)); self.broken[key] = true; return nil end
    self.icons[key] = frame
    return frame
end

function View:icon(parent, entry, x, y, size)
    local st = self.st
    local holder = self:box(parent, x, y, size, size, st.icon)
    local frame = self:icon_frame(entry.icon_url, size)
    if frame then
        lvgl.image(holder, { x = 0, y = 0 }):set_pixels(frame)
    else
        label(holder, { text = KIND_ICONS[entry.kind] or S.TH_LARGE, align = "center", style = { st.muted, st.title } })
        if type(entry.icon_url) == "string" and entry.icon_url ~= "" and not self.broken[entry.icon_url .. "#" .. size] then
            self.pending[#self.pending + 1] = { holder = holder, url = entry.icon_url, size = size }
        end
    end
end

local function tab_name(tab) return tab.badge and (tab.text .. " " .. tab.badge) or tab.text end
local function tab_caption(tab) return with_icon(tab.icon, tab_name(tab)) end
local function tab_symbol(tab) return tab.badge and with_icon(tab.icon, tab.badge) or tab.icon end

-- The richest caption style that fits every tab, so the tabs stay uniform; icons alone always fit.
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

function View:render_list(parent, x, y, w, h, scroll_y)
    local M, model, actions, st = self.M, self.model, self.actions, self.st
    local list = container(parent, { x = x, y = y, w = max(1, w), h = max(1, h), scroll = { dir = "ver", scrollbar = "auto" } })
    self.list = list
    if #model.items == 0 then
        self:label(list, with_icon(S.BOX_OPEN, model.empty), M.pad, M.pad, w - M.pad * 2, M.text_h * 3, "muted", false, false)
        return
    end
    local shown = self:shown_entry()
    local text_x, text_w = M.gap * 2 + M.icon, max(1, w - M.gap * 3 - M.icon)
    for index, entry in ipairs(model.items) do
        local selected = shown and shown.key == entry.key and not M.compact
        local row = container(list, {
            x = 0, y = (index - 1) * M.row_h, w = w, h = M.row_h,
            style = { main = { selected and st.row_sel or st.row, OPAQUE }, pressed = st.pressed },
            on = { clicked = function() actions.select(entry) end }
        })
        self:icon(row, entry, M.gap, floor((M.row_h - M.icon) / 2), M.icon)
        self:label(row, one_line(entry.name), text_x, M.row_title_y, text_w, M.text_h, "text")
        local d = model.describe(entry)
        local status_text = one_line(d.status)
        local status = self:label(row, status_text, text_x, M.row_sub_y, text_w, M.text_h, d.tone)
        self.rows[entry.key] = { entry = entry, status = status, text = status_text, tone = d.tone }
    end
    local footer_y = #model.items * M.row_h + M.gap
    if model.footer == "more" then
        self:button(list, with_icon(S.DOWN, model.t("load_more")), M.pad, footer_y, w - M.pad * 2, actions.more)
    elseif model.footer == "loading" then
        self:label(list, model.t("loading"), M.pad, footer_y, w - M.pad * 2, M.text_h, "muted")
    end
    if scroll_y and scroll_y > 0 then list:scroll_to_y(scroll_y, false) end
end

-- Version and size share a line when it fits `pixels`.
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

-- Primary action, optionally preceded by a square remove button.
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

-- ext_btn leaves the action button to the caller, e.g. the round footer.
function View:render_detail(parent, x, y, w, h, ext_btn)
    local entry = self:shown_entry()
    if not entry then return end
    local M, t, st = self.M, self.model.t, self.st
    local d = self.model.describe(entry)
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
    for _, line in ipairs(self:meta_lines(entry, info_w)) do self:label(info, one_line(line), 0, 0, "100%", M.text_h, "muted") end
    local bar = self:bar(scroll, st.bar_bg, d.progress)
    self.detail = { entry = entry, status = status, text = status_text, tone = d.tone, bar = bar }
    if entry.description and entry.description ~= "" then label(scroll, { text = entry.description, w = "100%", h = "content", style = st.muted }) end
    if type(entry.peripherals) == "table" and #entry.peripherals > 0 then
        label(scroll, { text = t("peripherals", table.concat(entry.peripherals, ", ")), w = "100%", h = "content", style = st.text })
    end
    if not ext_btn then self:detail_action(parent, entry, x + M.pad, y + h - M.button_h, w - M.pad * 2) end
end

-- Status text in the band [y, y + h) with a progress strip along the band top, both clipped to the outline.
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

function View:header_actions(parent, right, y)
    local M, actions = self.M, self.actions
    local size = M.button_h
    self:icon_button(parent, S.REFRESH, right - size, y, size, actions.refresh)
    self:button(parent, self.model.language_button, right - size * 2 - M.gap, y, size, actions.language)
    return size * 2 + M.gap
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
        self:label(self.screen, one_line(model.title), title_x, floor((M.header_h - M.title_h) / 2), title_w, M.title_h, "text", true)
    end
    self:box(self.screen, 0, M.header_h - 1, self.width, 1, st.line)
    if model.page == "detail" then
        local bx, bw = self:fit(0, self.width, content_y, content_h)
        self:render_detail(self.screen, bx, content_y, bw, content_h)
        return
    end
    local tx, tw = self:fit(0, self.width, content_y, M.tab_h)
    local count = #model.tabs
    local tab_w = floor(tw / count)
    local captions, active = self:tab_captions(tab_w - M.gap), self:current_tab()
    for index, tab in ipairs(model.tabs) do
        local w = index == count and tw - tab_w * (count - 1) or tab_w
        self:button(self.screen, captions[index], tx + (index - 1) * tab_w, content_y, w, function() actions.tab(tab.id) end, index == active and "accent" or nil, M.tab_h, st.flat)
    end
    local list_y, list_h = content_y + M.tab_h, content_h - M.tab_h
    local lx, lw = self:fit(0, self.width, list_y, list_h)
    self:render_list(self.screen, lx, list_y, lw, list_h, scroll_y)
end

-- Round panels stack a centered header, the body, a status line and a centered action cluster at the bottom.
function View:render_round(scroll_y)
    local M, model, actions, st = self.M, self.model, self.actions, self.st
    local size, gap, width = M.button_h, M.gap, self.width
    local head_w = floor(width * ROUND_HEAD_RATIO)
    local head_y = self.frame:top_for(head_w, M.tab_h) or M.pad
    local entry = model.page == "detail" and self:shown_entry()
    if entry then
        label(self.screen, {
            text = one_line(entry.name), align = "top_mid", y = head_y + floor((M.tab_h - M.title_h) / 2),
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
        self:detail_action(self.screen, entry, cx + size + gap, cluster_y, cluster_w - size - gap, size)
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
    if entry then self:render_detail(self.screen, bx, body_y, bw, body_h, true) else self:render_list(self.screen, bx, body_y, bw, body_h, scroll_y) end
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
    self:label(header, one_line(model.title), M.sidebar_w + M.pad, floor((M.header_h - M.title_h) / 2), title_w, M.title_h, "text", true)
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
    self:render_list(self.screen, x, content_y, list_w, content_h, scroll_y)
    self:box(self.screen, x + list_w, content_y, 1, content_h, st.line)
    self:render_detail(self.screen, x + list_w + 1, content_y, w - list_w - 1, content_h)
end

-- Rebuilds every widget from model; actions receives user intents.
function View:render(model, actions)
    local scroll_y
    if self.list and self.tab == model.tab and self.page == model.page then
        local _, sy = self.list:get_scroll()
        scroll_y = sy
    end
    self.screen:clean()
    self.model, self.actions, self.tab, self.page = model, actions, model.tab, model.page
    self.rows, self.pending, self.list, self.detail, self.status, self.progress = {}, {}, nil, nil, nil, nil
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

-- Refreshes progress, icons and status texts in place, without rebuilding widgets.
function View:update(model)
    self.model = model
    for _, row in pairs(self.rows) do set_status(row, self.model.describe(row.entry)) end
    self:update_icons()
    if self.detail then
        local d = self.model.describe(self.detail.entry)
        set_status(self.detail, d)
        set_bar(self.detail.bar, d.progress)
    end
    if self.status then
        local notice = one_line(self.model.notice)
        if self.status_text ~= notice then self.status_text = notice; self.status:set_text(notice) end
        set_bar(self.progress, self.model.progress)
    end
end

return View
