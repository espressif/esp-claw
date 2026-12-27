-- Shared controls. Interactive rows own the hit area, including their icons and labels.
local lvgl = require("lvgl")
local S = lvgl.SYMBOL
local max, min = math.max, math.min
local W = {}

function W.enter(obj, ctx, back)
    if ctx.motion then
        local dx = ctx.M.inset * (back and -1 or 1)
        obj:animate({ prop = "translate_x", from = dx, to = 0, duration = 145, easing = "ease_out" })
    end
end

function W.line(parent, gap, h)
    return lvgl.container(parent, {
        w = "100%", h = h or "content", style = { pad_column = gap },
        flex = { flow = "row", main = "start", cross = "center", track = "center" },
    })
end

local function tap_events(on_click, slop)
    local start_x, start_y
    local function within_tap(e)
        if not start_x then return false end
        local dx, dy = e.x - start_x, e.y - start_y
        return dx * dx + dy * dy <= slop * slop
    end
    return {
        pressed = function(e) start_x, start_y = e.x, e.y end,
        press_lost = function() start_x, start_y = nil, nil end,
        pressing = function(e)
            -- A drag stays cancelled even if the finger returns to its starting point.
            if start_x and e.x and not within_tap(e) then
                start_x, start_y = nil, nil
                e.target:set_state("pressed", false)
            end
        end,
        clicked = function(e)
            -- Keyboard and synthetic clicks have no pointer coordinates.
            local allow = not e.x or within_tap(e)
            start_x, start_y = nil, nil
            if allow then on_click(e) end
        end,
    }
end

function W.button(parent, ctx, label, on_click, kind, width)
    local st = ctx.st
    local base = kind == "accent" and st.btn_accent or kind == "danger" and st.btn_danger
    return lvgl.button(parent, {
        text = label, unstyled = true, w = width or "100%", h = ctx.M.btn_h,
        style = { main = base and { st.btn, base } or st.btn, pressed = st.pressed },
        flags = on_click and { press_lock = false } or nil,
        on = on_click and tap_events(on_click, ctx.M.tap_slop) or nil,
    })
end

function W.header(parent, ctx, opts)
    local m, st = ctx.M, ctx.st
    local width = opts.w or m.w
    local pad = m.round and 0 or min(m.pad + m.gap // 2, width // 12)
    local bar = lvgl.container(parent, {
        x = opts.x or 0, y = opts.y or 0, w = width, h = m.header_h,
        style = { pad_left = pad, pad_right = pad },
    })
    local action = opts.right_text and (width < 300 and S.REFRESH or S.REFRESH .. "  " .. opts.right_text)
    local side = m.btn_h
    if action then side = max(side, ctx.sub_font:measure(action) + 2 * m.gap) end
    if opts.on_back then
        local icon = opts.home and S.LEFT or S.ANGLE_LEFT
        W.button(bar, ctx, icon, opts.on_back, nil, m.btn_h):align("left_mid")
    end
    if action then
        local button = W.button(bar, ctx, action, opts.on_right, "accent", side)
        button:set_style({ font = ctx.sub_font })
        button:align("right_mid")
    elseif opts.right_spinner then
        local size = m.btn_h * 2 // 3
        lvgl.spinner(bar, { w = size, h = size, align = "right_mid" })
    end
    local centered = opts.on_back or m.round
    local available = width - 2 * pad - (centered and 2 * (side + m.gap) or side)
    local style = st.title
    local left, height = 0, m.title_font * 3 // 2
    if opts.on_back and not action and not opts.right_spinner and available < ctx.title_font:measure(opts.title) then
        -- Narrow screens can use the empty action slot for a longer title.
        centered, left = false, side + m.gap
        available = width - 2 * pad - left
    end
    if opts.home and ctx.hero_font:measure(opts.title) <= available then
        style = st.hero
    elseif available < ctx.title_font:measure(opts.title) then
        style, height = st.text, m.font * 3 // 2
    end
    lvgl.label(bar, {
        text = opts.title, x = left, w = available, h = opts.home and "content" or height, long_mode = "dot",
        align = centered and "center" or "left_mid",
        style = { style, { text_align = centered and "center" or "left" } },
    })
end

function W.scroll_page(parent, ctx)
    local m = ctx.M
    return lvgl.container(parent, {
        w = "100%", h = "100%",
        style = { pad_left = m.pad, pad_right = m.pad, pad_bottom = m.pad, pad_row = m.gap },
        flex = { flow = "column", cross = "center" },
        scroll = { dir = "ver", scrollbar = "off" },
    })
end

function W.section_title(parent, ctx, text)
    return lvgl.label(parent, {
        text = text, w = "100%", long_mode = "dot",
        style = { ctx.st.sub, { pad_left = ctx.M.inset } },
    })
end

function W.card(parent, ctx, padded)
    local m = ctx.M
    return lvgl.container(parent, {
        -- Containers start with a local transparent background overriding shared style opacity.
        w = "100%", h = "content", style = { ctx.st.card, { bg_opa = 255, pad = padded and m.inset or 0, pad_row = padded and m.gap or 0 } },
        flex = { flow = "column" },
    })
end

function W.badge(parent, ctx, icon, color, size)
    local box = lvgl.container(parent, {
        w = size, h = size, style = { bg_color = color, radius = size * 3 // 10 },
    })
    lvgl.label(box, {
        text = icon, align = "center",
        style = { size >= ctx.M.title_font * 1.65 and ctx.st.title or ctx.st.text, { text_color = ctx.C.white } },
    })
end

function W.row(parent, ctx, opts)
    local m, st, c = ctx.M, ctx.st, ctx.C
    local inset = opts.inset or m.inset
    local gap = m.gap
    local row = lvgl.container(parent, {
        w = "100%", h = opts.h or m.row_h,
        style = { main = opts.active and st.active or st.row, pressed = opts.on_click and st.pressed or nil },
        flex = { flow = "row", cross = "center", track = "center" },
        flags = opts.on_click and { press_lock = false } or nil,
        on = opts.on_click and tap_events(opts.on_click, m.tap_slop) or nil,
    })
    row:set_style({ pad_left = inset, pad_right = inset, pad_column = gap, bg_opa = opts.active and 255 or nil })
    local lead = 0
    if opts.badge then
        W.badge(row, ctx, opts.icon, opts.badge, m.badge)
        lead = m.badge + gap
    elseif opts.icon then
        lvgl.label(row, { text = opts.icon, style = { text_color = opts.icon_color or c.accent } })
        lead = ctx.font:measure(opts.icon) + gap
    end
    local col = lvgl.container(row, {
        w = 1, h = "content", flex = { flow = "column", grow = 1 }, style = { pad_row = 1 },
    })
    lvgl.label(col, { text = opts.title, w = "100%", h = opts.wrap and "content" or m.font * 3 // 2,
                      long_mode = opts.wrap and "wrap" or "dot", style = opts.compact and { st.sub, { text_color = c.text } } or st.text })
    local summary
    if opts.subtitle then
        summary = lvgl.label(col, { text = opts.subtitle, w = "100%", h = m.sub_font * 3 // 2, long_mode = "dot", style = st.sub })
    end
    if opts.status then
        lvgl.label(row, {
            text = S.OK .. " " .. opts.status,
            style = { st.sub, { text_color = c.success, bg_color = c.connected, radius = 999, pad_left = gap,
                                pad_right = gap, pad_top = gap // 3, pad_bottom = gap // 3 } },
        })
    elseif opts.value and opts.value ~= "" then
        -- Reserve the full title before fitting an arbitrary SSID, version or translated value.
        local space = (opts.width or m.inner_w) - 2 * inset - lead - ctx.font:measure(opts.title) - gap
        if opts.arrow then space = space - gap - ctx.font:measure(S.ANGLE_RIGHT) end
        if space >= 2 * m.sub_font and (not opts.hide_partial or space >= ctx.sub_font:measure(opts.value)) then
            summary = lvgl.label(row, {
                text = opts.value, w = min(space, (ctx.sub_font:measure(opts.value))), h = m.sub_font * 3 // 2, long_mode = "dot", style = st.sub,
            })
        end
    end
    if opts.checked then lvgl.label(row, { text = S.OK, style = { text_color = c.accent } }) end
    if opts.locked then lvgl.label(row, { text = S.LOCK, style = st.sub }) end
    if opts.arrow then lvgl.label(row, { text = S.ANGLE_RIGHT, style = { text_color = c.faint } }) end
    if opts.separator then
        lvgl.container(row, {
            align = "bottom_left", x = lead, w = (opts.width or m.inner_w) - 2 * inset - lead, h = 1,
            flags = { ignore_layout = true }, style = { bg_color = c.border },
        })
    end
    return summary
end

function W.switch_row(parent, ctx, opts)
    local m, st = ctx.M, ctx.st
    local r = W.line(parent, m.gap, m.row_h)
    r:set_style({ pad_left = m.inset, pad_right = m.inset })
    local lbl = lvgl.label(r, { text = opts.title, w = 1, long_mode = "wrap", style = st.text })
    lbl:set_flex_grow(1)
    local sw = lvgl.switch(r, {
        w = m.font * 5 // 2, h = m.font * 3 // 2, checked = opts.checked,
        style = { main = st.sw_main, ["indicator:checked"] = st.sw_checked,
                  knob = { bg_color = ctx.C.white, pad = -2, border_width = ctx.C.mono and 1 or 0, border_color = ctx.C.text } },
    })
    sw:on("value_changed", function() opts.on_change(sw:get_value()) end)
end

function W.slider_card(parent, ctx, opts)
    local m, st = ctx.M, ctx.st
    local card = W.card(parent, ctx, true)
    local top = W.line(card, m.gap)
    if not m.narrow then lvgl.label(top, { text = opts.icon, style = { text_color = opts.color } }) end
    local label = lvgl.label(top, { text = opts.title, w = 1, long_mode = "wrap", style = st.text })
    label:set_flex_grow(1)
    local value = lvgl.label(top, { text = opts.value .. opts.unit, style = { text_color = opts.color } })
    local sl = lvgl.slider(card, {
        w = "100%", h = m.slider_h, min = opts.min, max = opts.max, value = opts.value,
        style = { main = st.bar_bg, indicator = { st.bar_ind, { bg_color = opts.color } }, knob = st.knob },
        flags = { gesture_bubble = false },
        ext_click_area = min(10, m.inset),
    })
    sl:on("value_changed", function()
        local v = sl:get_value()
        value:set_text(v .. opts.unit)
        opts.on_preview(v)
    end)
    -- Preview live, but persist only once when the drag ends.
    local committed = opts.value
    local function commit()
        local v = sl:get_value()
        if v == committed then return end
        local ok = opts.on_commit(v)
        if ok then
            committed = v
        else
            -- Revert live hardware preview and slider UI when persistence fails so the same value can be retried.
            if opts.on_preview then opts.on_preview(committed) end
            if sl:is_valid() then
                sl:set_value(committed, false)
                value:set_text(committed .. opts.unit)
            end
        end
    end
    sl:on("released", commit)
    sl:on("press_lost", commit)
end

return W
