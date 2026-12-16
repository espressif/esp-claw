-- LVGL rendering of the App Store for rectangular, rounded and round panels.
-- The view owns widgets and decoded icons only; every decision comes from the model built by app_store.lua.
local lvgl, image = require("lvgl"), require("image")

local S = lvgl.SYMBOL
local C = {
    bg = "#0b0e10", panel = "#121619", surface = "#1b2025", selected = "#202b27",
    text = "#f5f7f8", muted = "#929ba5", accent = "#43e98b", danger = "#ff5c65", line = "#2a3137"
}
local TONES = { accent = C.accent, danger = C.danger, muted = C.muted, text = C.text }
local KIND_ICONS = { app = S.TH_LARGE, skill = S.PUZZLE_PIECE, account = S.USER_CIRCLE }
local PROGRESS_H = 3
local ROUND_HEAD_RATIO, ROUND_ACTION_RATIO = 0.5, 0.42
local ROUND_DOT, ROUND_DOT_STEP = 4, 9
-- Round panels below this side length shrink rows so the narrow body still shows two of them.
local ROUND_SMALL_MAX_SIDE = 300
local ROUND_SMALL = { button_h = 34, tab_h = 34, row_h = 48, icon = 34, detail_icon = 44, row_title_y = 3, row_sub_y = 25 }
local WIDE_LIST_RATIO = 0.46
local BYTES_PER_KB = 1024

local View = {}
View.__index = View

local function metrics(frame, width, height)
    local round = frame.shape == "circle"
    local compact = round or width < 560 or height < 540
    local tiny = width < 180
    local m = {
        round = round, compact = compact, tiny = tiny, pad = tiny and 4 or compact and 8 or 16, gap = tiny and 3 or 8,
        radius = tiny and 4 or 7, header_h = tiny and 34 or compact and 48 or 64, status_h = tiny and 20 or 30,
        button_h = tiny and 28 or 40, tab_h = tiny and 26 or 38, text_h = tiny and 15 or 22,
        title_h = tiny and 18 or compact and 28 or 36, row_h = tiny and 46 or compact and 66 or 74,
        icon = tiny and 30 or compact and 44 or 50, detail_icon = tiny and 38 or compact and 58 or 72,
        font_unit = tiny and 6 or compact and 8 or 9, title_unit = tiny and 8 or compact and 12 or 14, row_title_y = tiny and 4 or 9,
        row_sub_y = tiny and 23 or compact and 36 or 41,
        sidebar_w = compact and 0 or math.max(156, math.min(220, math.floor(width * 0.22)))
    }
    if round and math.min(width, height) < ROUND_SMALL_MAX_SIDE then
        for key, value in pairs(ROUND_SMALL) do m[key] = value end
    end
    return m
end

-- Estimated glyph width: non-ASCII glyphs (CJK, symbols) count as 1.7 Latin glyphs of width `unit`.
local function glyph_width(cp, unit)
    return cp < 128 and unit or math.floor(unit * 1.7)
end

local function text_width(text, unit)
    local width = 0
    for _, cp in utf8.codes(text) do width = width + glyph_width(cp, unit) end
    return width
end

-- Shortens text to roughly `pixels` wide.
local function compact(text, pixels, unit)
    text = tostring(text or ""):gsub("%s+", " ")
    local used, last = 0, 0
    for pos, cp in utf8.codes(text) do
        used = used + glyph_width(cp, unit)
        if used > pixels then return text:sub(1, last) .. "…" end
        if used <= pixels - unit * 2 then last = (utf8.offset(text, 2, pos) or (#text + 1)) - 1 end
    end
    return text
end

local function with_icon(icon, text)
    return icon .. " " .. text
end

function View.new(screen, frame, preview)
    local self = setmetatable({ screen = screen, frame = frame, preview = preview, icons = {}, broken = {} }, View)
    self.width, self.height = screen:get_size()
    local compact_mode = self.width < 560 or self.height < 540
    self.font = lvgl.font_load({ size = self.width < 180 and 11 or compact_mode and 16 or 18, cache_size = 96 })
    self.title_font = lvgl.font_load({ size = self.width < 180 and 14 or compact_mode and 21 or 28, cache_size = 48 })
    lvgl.set_default_font(self.font)
    screen:set_style({ bg_color = C.bg, pad = 0 })
    screen:set_flag("scrollable", false)
    screen:load()
    return self
end

-- Releases decoded icons; widgets go away with lvgl.deinit().
function View:close()
    for key, frame in pairs(self.icons) do
        frame:release()
        self.icons[key] = nil
    end
end

-- --- Primitives ---

function View:label(parent, text, x, y, w, h, color, large)
    return lvgl.label(parent, {
        text = text, x = x, y = y, w = w, h = h or self.M.text_h,
        style = { text_color = color or C.text, font = large and self.title_font or self.font },
    })
end

function View:center_label(parent, text, y, color, large)
    return lvgl.label(parent, {
        text = text, align = "top_mid", y = y,
        style = { text_color = color or C.text, font = large and self.title_font or self.font },
    })
end

function View:box(parent, x, y, w, h, color, radius)
    return lvgl.container(parent, {
        x = x, y = y, w = math.max(1, w), h = math.max(1, h),
        style = { radius = radius or 0, bg_color = color or C.panel },
    })
end

function View:line(parent, x, y, w)
    return self:box(parent, x, y, w, 1, C.line)
end

function View:vline(parent, x, y, h)
    return self:box(parent, x, y, 1, h, C.line)
end

function View:scroller(parent, x, y, w, h)
    return lvgl.container(parent, {
        x = x, y = y, w = math.max(1, w), h = math.max(1, h),
        scroll = { dir = "ver", scrollbar = "auto" },
    })
end

-- Intersects [x, x + w) with the part of the band [y, y + h) the panel can show.
function View:fit(x, w, y, h)
    local fx, fw = self.frame:span(y, h)
    local left, right = math.max(x, fx), math.min(x + w, fx + fw)
    return left, math.max(0, right - left)
end

function View:button(parent, text, x, y, w, action, kind, h)
    local fill = kind == "accent" and C.accent or kind == "danger" and C.danger or C.surface
    local color = (kind == "accent" or kind == "danger") and C.bg or C.text
    local b = lvgl.button(parent, {
        text = text, x = x, y = y, w = w, h = h or self.M.button_h,
        style = { radius = self.M.radius, pad = 0, border_width = 0, bg_color = fill, text_color = color, font = self.font },
    })
    if action then b:on("clicked", action) end
    return b
end

-- Symbol buttons use the title font so glyphs stay legible next to body text.
function View:icon_button(parent, symbol, x, y, w, action, kind, h)
    local b = self:button(parent, symbol, x, y, w, action, kind, h)
    b:set_style({ font = self.title_font })
    return b
end

-- Covers everything outside the outline with a thick rounded border so other panels can be previewed.
function View:shape_mask(parent)
    local f = self.frame
    local r = f.radius
    if r <= 0 then return end
    local b = math.ceil(math.sqrt((f.ox + r) ^ 2 + (f.oy + r) ^ 2) - r) + 2
    lvgl.container(parent, {
        x = f.ox - b, y = f.oy - b, w = f.rw + b * 2, h = f.rh + b * 2,
        style = { radius = math.ceil(r + b), border_width = b, border_color = "#000000" },
    })
end

function View:icon_frame(url, size)
    if type(url) ~= "string" or url == "" then return nil end
    local key = url .. "#" .. size
    if not key or self.broken[key] then return nil end
    if self.icons[key] then return self.icons[key] end
    local path = self.model.icon_path(url)
    if not path then return nil end
    local ok, frame = pcall(function()
        local source <close> = image.load_file(path)
        return image.resize(source, { width = size, height = size, format = image.RGB565 })
    end)
    if not ok then
        print("[AppStore] icon: " .. tostring(frame))
        self.broken[key] = true
        return nil
    end
    self.icons[key] = frame
    return frame
end

function View:icon(parent, entry, x, y, size)
    local holder = self:box(parent, x, y, size, size, C.surface, self.M.radius)
    local frame = self:icon_frame(entry.icon_url, size)
    if frame then
        lvgl.image(holder, { x = 0, y = 0 }):set_pixels(frame)
    else
        lvgl.label(holder, { text = KIND_ICONS[entry.kind] or S.TH_LARGE, align = "center", style = { text_color = C.muted, font = self.title_font } })
    end
end

-- --- Sections ---

local function tab_name(tab)
    return tab.badge and (tab.text .. " " .. tab.badge) or tab.text
end

local function tab_caption(tab)
    return with_icon(tab.icon, tab_name(tab))
end

local function tab_symbol(tab)
    return tab.badge and with_icon(tab.icon, tab.badge) or tab.icon
end

-- The richest caption style that fits every tab, so the tabs stay uniform; icons alone always fit.
function View:tab_captions(pixels)
    local captions
    for _, style in ipairs({ tab_caption, tab_name, tab_symbol }) do
        local fits = true
        captions = {}
        for index, tab in ipairs(self.model.tabs) do
            captions[index] = style(tab)
            fits = fits and compact(captions[index], pixels, self.M.font_unit) == captions[index]
        end
        if fits then break end
    end
    return captions
end

function View:current_tab()
    for index, tab in ipairs(self.model.tabs) do
        if tab.id == self.model.tab then return index end
    end
    return 1
end

function View:render_list(parent, x, y, w, h)
    local M, model, actions = self.M, self.model, self.actions
    local list = self:scroller(parent, x, y, w, h)
    if #model.items == 0 then
        self:label(list, with_icon(S.BOX_OPEN, model.empty), M.pad, M.pad, w - M.pad * 2, M.text_h * 3, C.muted)
        return
    end
    local shown = self:shown_entry()
    local text_x, text_w = M.gap * 2 + M.icon, w - M.gap * 3 - M.icon
    for index, entry in ipairs(model.items) do
        local row_y = (index - 1) * M.row_h
        local selected = shown and shown.key == entry.key and not M.compact
        local row = self:box(list, 0, row_y, w - 2, M.row_h, selected and C.selected or C.panel)
        row:set_flag("clickable", true)
        row:on("clicked", function() actions.select(entry) end)
        self:icon(row, entry, M.gap, math.floor((M.row_h - M.icon) / 2), M.icon)
        self:label(row, compact(entry.name, text_w, M.font_unit), text_x, M.row_title_y, text_w, M.text_h, C.text)
        local d = model.describe(entry)
        local status = self:label(row, compact(d.status, text_w, M.font_unit), text_x, M.row_sub_y, text_w, M.text_h, TONES[d.tone])
        self.rows[entry.key] = { entry = entry, label = status, w = text_w }
        self:line(list, M.gap, row_y + M.row_h - 1, w - M.gap * 2)
    end
    local footer_y = #model.items * M.row_h + M.gap
    if model.footer == "more" then
        self:button(list, with_icon(S.DOWN, model.t("load_more")), M.pad, footer_y, w - M.pad * 2, actions.more)
    elseif model.footer == "loading" then
        self:label(list, model.t("loading"), M.pad, footer_y, w - M.pad * 2, M.text_h, C.muted)
    end
end

function View:shown_entry()
    if self.model.selected then return self.model.selected end
    return not self.M.compact and self.model.items[1] or nil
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
    if #first > 1 and text_width(joined, self.M.font_unit) > pixels then
        table.move(first, 1, #first, 1, lines)
    elseif #first > 0 then
        lines[1] = joined
    end
    if entry.author then lines[#lines + 1] = t("by", entry.author) end
    return lines
end

-- Primary action, optionally preceded by a square remove button.
function View:detail_action(parent, entry, x, y, w, h)
    local M, d, actions, t = self.M, self.model.describe(entry), self.actions, self.model.t
    h = h or M.button_h
    if d.cancel then
        self:button(parent, with_icon(S.CLOSE, t("cancel")), x, y, w, function() actions.cancel(entry) end, nil, h)
        return
    end
    if d.secondary then
        self:icon_button(parent, S.TRASH, x, y, h, function() actions.secondary(entry) end, "danger", h)
        x, w = x + h + M.gap, w - h - M.gap
    end
    if d.action then
        local caption = with_icon(d.action_icon, d.action)
        local primary = function() actions.primary(entry) end
        if compact(caption, w - M.gap * 2, M.font_unit) == caption then
            self:button(parent, caption, x, y, w, primary, d.action_kind, h)
        else
            self:icon_button(parent, d.action_icon, x, y, w, primary, d.action_kind, h)
        end
    end
end

-- external_action leaves the action button to the caller, e.g. the round footer.
function View:render_detail(parent, x, y, w, h, external_action)
    local entry = self:shown_entry()
    if not entry then return end
    local M, t = self.M, self.model.t
    local d = self.model.describe(entry)
    local scroll = self:scroller(parent, x, y, w, external_action and h or h - M.button_h - M.gap)
    local top, inner_w = M.pad, w - M.pad * 2
    self:icon(scroll, entry, M.pad, top, M.detail_icon)
    local info_x = M.pad * 2 + M.detail_icon
    local info_w = w - info_x - M.pad
    self:label(scroll, compact(entry.name, info_w, M.title_unit), info_x, top, info_w, M.title_h, C.text, true)
    local status = self:label(scroll, compact(d.status, info_w, M.font_unit), info_x, top + M.title_h + 2, info_w, M.text_h, TONES[d.tone])
    local meta_y = top + M.title_h + M.text_h + 4
    for _, text in ipairs(self:meta_lines(entry, info_w)) do
        self:label(scroll, compact(text, info_w, M.font_unit), info_x, meta_y, info_w, M.text_h, C.muted)
        meta_y = meta_y + M.text_h
    end
    local track_y = math.max(top + M.detail_icon, meta_y) + M.gap
    local track = self:box(scroll, M.pad, track_y, inner_w, PROGRESS_H, C.surface)
    local fill = self:box(track, 0, 0, 1, PROGRESS_H, C.accent)
    self.detail = { entry = entry, status = status, track = track, fill = fill, track_w = inner_w, status_w = info_w }
    self:update_detail()
    local cursor = track_y + PROGRESS_H + M.gap
    local description = entry.description or ""
    -- One spare line absorbs word-wrap slack in the width estimate.
    local desc_lines = description == "" and 1 or math.ceil(text_width(description, M.font_unit) / math.max(1, inner_w)) + 1
    local desc_h = desc_lines * M.text_h
    self:label(scroll, description, M.pad, cursor, inner_w, desc_h, C.muted)
    cursor = cursor + desc_h + M.gap
    if type(entry.peripherals) == "table" and #entry.peripherals > 0 then
        self:label(scroll, t("peripherals", table.concat(entry.peripherals, ", ")), M.pad, cursor, inner_w, M.text_h * 2, C.text)
    end
    if not external_action then self:detail_action(parent, entry, x + M.pad, y + h - M.button_h, w - M.pad * 2) end
end

-- Status text centered in the band [y, y + h) with a progress strip along the band top, both clipped to the outline.
function View:render_status(y, h, centered)
    local M = self.M
    local text_y = y + math.floor((h - M.text_h) / 2)
    local sx, sw = self:fit(0, self.width, text_y, M.text_h)
    self.status_w = math.max(0, sw - M.pad * 2)
    local text = compact(self.model.notice, self.status_w, M.font_unit)
    self.status = centered and self:center_label(self.screen, text, text_y, C.muted) or self:label(self.screen, text, sx + M.pad, text_y, self.status_w, M.text_h, C.muted)
    self.progress_x, self.progress_w = self:fit(0, self.width, y, PROGRESS_H)
    self.progress = self:box(self.screen, self.progress_x, y, 1, PROGRESS_H, C.accent)
    self:update_status()
end

function View:header_actions(parent, right, y)
    local M, actions = self.M, self.actions
    local size = M.button_h
    self:icon_button(parent, S.REFRESH, right - size, y, size, actions.refresh)
    self:button(parent, self.model.language_button, right - size * 2 - M.gap, y, size, actions.language)
    return size * 2 + M.gap
end

function View:render_compact()
    local M, model, actions = self.M, self.model, self.actions
    local content_y, content_h = M.header_h, self.height - M.header_h - M.status_h
    local back_w = M.tiny and 28 or 54
    local action_y = math.floor((M.header_h - M.button_h) / 2)
    local hx, hw = self:fit(0, self.width, action_y, M.button_h)
    self:icon_button(self.screen, S.LEFT, hx + M.pad, action_y, back_w, actions.back)
    local right_w = self:header_actions(self.screen, hx + hw - M.pad, action_y)
    local title_x = hx + M.pad + back_w + M.gap
    local title_w = hw - back_w - right_w - M.pad * 2 - M.gap * 2
    if not M.tiny and title_w >= 20 then
        self:label(self.screen, compact(model.title, title_w, M.title_unit), title_x, math.floor((M.header_h - M.title_h) / 2), title_w, M.title_h, C.text, true)
    end
    self:line(self.screen, 0, M.header_h - 1, self.width)
    if model.page == "detail" then
        local bx, bw = self:fit(0, self.width, content_y, content_h)
        self:render_detail(self.screen, bx, content_y, bw, content_h)
        return
    end
    local tx, tw = self:fit(0, self.width, content_y, M.tab_h)
    local count = #model.tabs
    local tab_w = math.floor(tw / count)
    local captions = self:tab_captions(tab_w - M.gap)
    local active = self:current_tab()
    for index, tab in ipairs(model.tabs) do
        local w = index == count and tw - tab_w * (count - 1) or tab_w
        local b = self:button(self.screen, captions[index], tx + (index - 1) * tab_w, content_y, w, function() actions.tab(tab.id) end, index == active and "accent" or nil, M.tab_h)
        b:set_style({ radius = 0 })
    end
    local list_y, list_h = content_y + M.tab_h, content_h - M.tab_h
    local lx, lw = self:fit(0, self.width, list_y, list_h)
    self:render_list(self.screen, lx, list_y, lw, list_h)
end

-- Round panels stack a centered header, the body, a status line and a centered action cluster at the bottom.
function View:render_round()
    local M, model, actions = self.M, self.model, self.actions
    local size, gap, width = M.button_h, M.gap, self.width
    local head_w = math.floor(width * ROUND_HEAD_RATIO)
    local head_y = self.frame:top_for(head_w, M.tab_h) or M.pad
    local entry = model.page == "detail" and self:shown_entry()
    if entry then
        self:center_label(self.screen, compact(entry.name, head_w, M.title_unit), head_y + math.floor((M.tab_h - M.title_h) / 2), C.text, true)
    else
        local active, count = self:current_tab(), #model.tabs
        local caption = self:tab_captions(head_w - gap * 2)[active]
        local pill = self:button(self.screen, caption, math.floor((width - head_w) / 2), head_y, head_w, function() actions.tab(model.tabs[active % count + 1].id) end, nil, M.tab_h)
        local dots_x = math.floor((head_w - ROUND_DOT_STEP * (count - 1) - ROUND_DOT) / 2)
        for index = 1, count do
            self:box(pill, dots_x + (index - 1) * ROUND_DOT_STEP, M.tab_h - ROUND_DOT - 3, ROUND_DOT, ROUND_DOT, index == active and C.accent or C.line, ROUND_DOT)
        end
    end
    local cluster_w = entry and size + gap + math.floor(width * ROUND_ACTION_RATIO) or size * 3 + gap * 2
    local cluster_y = self.frame:bottom_for(cluster_w, size) or (self.height - size - M.pad)
    local cx = math.floor((width - cluster_w) / 2)
    self:icon_button(self.screen, S.LEFT, cx, cluster_y, size, actions.back)
    if entry then
        self:detail_action(self.screen, entry, cx + size + gap, cluster_y, cluster_w - size - gap, size)
    else
        self:button(self.screen, model.language_button, cx + size + gap, cluster_y, size, actions.language)
        self:icon_button(self.screen, S.REFRESH, cx + (size + gap) * 2, cluster_y, size, actions.refresh)
    end
    local status_h = M.text_h + PROGRESS_H * 2
    local status_y = cluster_y - math.floor(gap / 2) - status_h
    self:render_status(status_y, status_h, true)
    local body_y = head_y + M.tab_h + math.floor(gap / 2)
    local body_h = status_y - math.floor(gap / 2) - body_y
    local bx, bw = self:fit(0, width, body_y, body_h)
    if entry then self:render_detail(self.screen, bx, body_y, bw, body_h, true) else self:render_list(self.screen, bx, body_y, bw, body_h) end
end

function View:render_wide()
    local M, model, actions = self.M, self.model, self.actions
    local content_y, content_h = M.header_h, self.height - M.header_h - M.status_h
    local header = self:box(self.screen, 0, 0, self.width, M.header_h, C.bg)
    local action_y = math.floor((M.header_h - M.button_h) / 2)
    local hx, hw = self:fit(0, self.width, action_y, M.button_h)
    self:icon_button(header, S.LEFT, hx + M.pad, action_y, M.button_h, actions.back)
    local brand_x = hx + M.pad + M.button_h + M.gap
    self:label(header, model.t("app_store"), brand_x, math.floor((M.header_h - M.text_h) / 2), M.sidebar_w - brand_x - M.gap, M.text_h, C.text)
    self:vline(header, M.sidebar_w - 1, 0, M.header_h)
    local right_w = self:header_actions(header, hx + hw - M.pad, action_y)
    local title_w = hx + hw - M.sidebar_w - M.pad * 3 - right_w
    self:label(header, compact(model.title, title_w, M.title_unit), M.sidebar_w + M.pad, math.floor((M.header_h - M.title_h) / 2), title_w, M.title_h, C.text, true)
    self:line(self.screen, 0, M.header_h - 1, self.width)
    local sidebar = self:box(self.screen, 0, content_y, M.sidebar_w, content_h, C.panel)
    local active, y = self:current_tab(), M.pad
    for index, tab in ipairs(model.tabs) do
        local sx, sw = self:fit(0, M.sidebar_w, content_y + y, M.button_h)
        self:button(sidebar, tab_caption(tab), sx + M.pad, y, sw - M.pad * 2, function() actions.tab(tab.id) end, index == active and "accent" or nil)
        y = y + M.button_h + M.gap
    end
    self:vline(self.screen, M.sidebar_w - 1, content_y, content_h)
    local x, w = self:fit(M.sidebar_w, self.width - M.sidebar_w, content_y, content_h)
    local list_w = math.floor(w * WIDE_LIST_RATIO)
    self:render_list(self.screen, x, content_y, list_w, content_h)
    self:vline(self.screen, x + list_w, content_y, content_h)
    self:render_detail(self.screen, x + list_w + 1, content_y, w - list_w - 1, content_h)
end

-- --- Public ---

-- Rebuilds every widget from model; actions receives user intents.
function View:render(model, actions)
    self.screen:clean()
    self.M, self.model, self.actions = metrics(self.frame, self.width, self.height), model, actions
    self.rows, self.detail, self.status, self.progress = {}, nil, nil, nil
    if self.M.round then
        self:render_round()
    else
        if self.M.compact then self:render_compact() else self:render_wide() end
        local status_y = self.height - self.M.status_h
        self:box(self.screen, 0, status_y, self.width, self.M.status_h, C.bg)
        self:line(self.screen, 0, status_y, self.width)
        self:render_status(status_y, self.M.status_h, false)
    end
    if self.preview then self:shape_mask(self.screen) end
end

function View:update_detail()
    local detail = self.detail
    if not detail then return end
    local d = self.model.describe(detail.entry)
    detail.status:set_text(compact(d.status, detail.status_w, self.M.font_unit))
    detail.status:set_style({ text_color = TONES[d.tone] })
    if d.progress then
        detail.fill:set_size(math.max(1, math.floor(detail.track_w * math.min(1, d.progress))), PROGRESS_H)
        detail.track:set_flag("hidden", false)
    else
        detail.track:set_flag("hidden", true)
    end
end

function View:update_status()
    if not self.status then return end
    self.status:set_text(compact(self.model.notice, self.status_w, self.M.font_unit))
    local progress = self.model.progress
    if progress then
        self.progress:set_size(math.max(1, math.floor(self.progress_w * math.min(1, progress))), PROGRESS_H)
        self.progress:set_flag("hidden", false)
    else
        self.progress:set_flag("hidden", true)
    end
end

-- Refreshes progress and status texts in place, without rebuilding widgets or decoding icons.
function View:update(model)
    self.model = model
    for _, row in pairs(self.rows) do
        local d = self.model.describe(row.entry)
        row.label:set_text(compact(d.status, row.w, self.M.font_unit))
        row.label:set_style({ text_color = TONES[d.tone] })
    end
    self:update_detail()
    self:update_status()
end

return View
