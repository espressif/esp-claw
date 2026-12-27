local lvgl = require("lvgl")
local time = require("time")

local function check(cond, msg)
    if not cond then
        error(msg or "check failed", 2)
    end
end

local function check_eq(actual, expected, msg)
    if actual ~= expected then
        error((msg or "check_eq failed") .. ": expected " .. tostring(expected) .. ", got " .. tostring(actual), 2)
    end
end

local function section(parent, title, width)
    local box = lvgl.container(parent, {
        w = width,
        h = 92,
        style = {
            bg_color = "#111827",
            bg_opa = 255,
            border_color = "#334155",
            border_width = 1,
            radius = 4,
            pad = 6,
            pad_row = 4,
        },
        flex = { flow = "column", main = "start", cross = "start" },
    })
    lvgl.label(box, { text = title, style = { text_color = "#e5e7eb" } })
    return box
end

lvgl.init({
    buffer_lines = 10,
    tick_ms = 5,
    task_period_ms = 10,
})

local ok, err = pcall(function()
    local test_year = 2026
    local test_month = 5
    local src_released = "S:/missing_released.bin"
    local src_pressed = "S:/missing_pressed.bin"

    local scr = lvgl.create_screen()
    local width, height = scr:get_size()
    scr:set_style({ bg_color = "#0f172a" })

    local root = lvgl.container(scr, {
        align = "center",
        w = width - 10,
        h = height - 10,
        style = {
            bg_color = "#020617",
            bg_opa = 255,
            border_width = 0,
            pad = 6,
            pad_row = 6,
        },
        flex = { flow = "column", main = "start", cross = "start" },
        scroll = { dir = "ver", scrollbar = "auto" },
    })

    lvgl.label(root, {
        text = "LVGL full test",
        style = { text_color = "#f8fafc" },
    })

    local box = section(root, "buttonmatrix / led / spinbox", width - 24)
    local row = lvgl.container(box, {
        w = width - 42,
        h = 58,
        style = { bg_opa = 0, border_width = 0, pad = 0, pad_column = 8 },
        flex = { flow = "row", main = "start", cross = "center" },
    })

    local matrix = lvgl.buttonmatrix(row, {
        w = 120,
        h = 54,
        map = { "A", "B", "\n", "C", "D" },
        one_checked = true,
    })
    check(matrix:set_map({ "One", "Two", "\n", "Three", "Four" }), "buttonmatrix set_map")
    check(matrix:set_one_checked(true), "buttonmatrix set_one_checked")
    check(matrix:set_selected(2), "buttonmatrix set_selected")
    check_eq(matrix:get_selected(), 2, "buttonmatrix selected index")
    check_eq(matrix:get_button_text(2), "Two", "buttonmatrix selected text")

    local led = lvgl.led(row, { w = 30, h = 30, color = "#22c55e", brightness = 64, lit = true })
    led:set_color("#ef4444")
    led:set_brightness(180)
    check_eq(led:get_brightness(), 180, "led brightness")
    led:turn_off()
    led:turn_on()
    led:toggle()
    led:toggle()
    check(type(led:on("clicked", function() end)) == "userdata", "led:on event subscription")
    check_eq(led:off("clicked"), 1, "led:off event unsubscribe")

    local spin = lvgl.spinbox(row, {
        w = 92,
        h = 38,
        min = -50,
        max = 200,
        value = 10,
        step = 5,
        digit_count = 3,
        dec_point_pos = 0,
        rollover = true,
    })
    check_eq(spin:get_value(), 10, "spinbox initial value")
    spin:set_range(-100, 300)
    spin:set_step(10)
    check_eq(spin:get_step(), 10, "spinbox step")
    spin:increment()
    check_eq(spin:get_value(), 20, "spinbox increment")
    spin:decrement()
    check_eq(spin:get_value(), 10, "spinbox decrement")
    spin:step_next()
    spin:step_prev()
    spin:set_value(123)
    check_eq(spin:get_value(), 123, "spinbox set_value")

    box = section(root, "calendar / canvas", width - 24)
    local calendar = lvgl.calendar(box, {
        w = width - 42,
        h = 132,
        today = { test_year, test_month, 15 },
        shown = { test_year, test_month },
        highlighted = {
            { test_year, test_month, 15 },
            { test_year, test_month, 20 },
        },
        day_names = { "Su", "Mo", "Tu", "We", "Th", "Fr", "Sa" },
    })
    calendar:set_today(test_year, test_month, 16)
    calendar:set_shown(test_year, test_month)
    calendar:set_highlighted({
        { test_year, test_month, 1 },
        { test_year, test_month, 16 },
    })
    local pressed = calendar:get_pressed_date()
    check(pressed == nil or type(pressed) == "table", "calendar pressed date result")

    local canvas = lvgl.canvas(root, { w = width - 24, h = 54, color_format = "rgb565" })
    canvas:fill_bg("#000000", 255)
    canvas:set_px(2, 2, "#ff0000", 255)
    canvas:set_px(8, 6, "#00ff00", 255)
    canvas:set_px(14, 10, "#0000ff", 255)
    local px = canvas:get_px(2, 2)
    check(type(px) == "table" and type(px.r) == "number" and type(px.g) == "number" and type(px.b) == "number",
        "canvas get_px color table")
    local rgb565_canvas = lvgl.canvas(root, { w = 2, h = 2, color_format = "rgb565" })
    check(rgb565_canvas:set_rgb565_data(string.char(0x00, 0xf8, 0xe0, 0x07, 0x1f, 0x00, 0xff, 0xff), "le") == true,
        "canvas set_rgb565_data")

    box = section(root, "chart", width - 24)
    local chart = lvgl.chart(box, {
        w = width - 42,
        h = 74,
        type = "line",
        point_count = 6,
        min = -20,
        max = 120,
        update_mode = "shift",
    })
    local series_a = chart:add_series("#38bdf8", "primary_y")
    local series_b = chart:add_series("#f97316", "secondary_y")
    chart:set_type("bar")
    chart:set_type("line")
    chart:set_point_count(6)
    chart:set_range(0, 100)
    chart:set_range(-50, 50, "secondary_y")
    chart:set_series_values(series_a, { 10, 20, 35, 50, 75, 90 })
    chart:set_series_values(series_b, { -10, -5, 0, 5, 10, 15 })
    chart:set_next_value(series_a, 60)
    chart:set_next_value(series_b, 20)
    chart:refresh()

    box = section(root, "imagebutton / tabview", width - 24)
    local imgbtn = lvgl.imagebutton(box, {
        w = 92,
        h = 36,
        style = { bg_color = "#1d4ed8", bg_opa = 255 },
        src = src_released,
    })
    imgbtn:set_src("released", src_released)
    imgbtn:set_src("pressed", src_pressed)
    imgbtn:set_button_state("released")
    imgbtn:set_button_state("pressed")
    imgbtn:set_button_state("released")

    local tabview = lvgl.tabview(root, { w = width - 24, h = 112, tab_bar_position = "top", tab_bar_size = 30 })
    local tab_a = tabview:add_tab("Tab A")
    local tab_b = tabview:add_tab("Tab B")
    local tab_c = tabview:add_tab("Tab C")
    lvgl.label(tab_a, { text = "button " .. matrix:get_button_text(matrix:get_selected()) })
    lvgl.label(tab_b, { text = "canvas r=" .. tostring(px.r) })
    lvgl.label(tab_c, { text = "chart series ok" })
    check_eq(tabview:get_tab_count(), 3, "tabview tab count")
    tabview:set_active(2)
    check_eq(tabview:get_active(), 2, "tabview active tab")
    tabview:set_tab_text(3, "Done")

    box = section(root, "tileview / spangroup", width - 24)
    local tileview = lvgl.tileview(box, { w = width - 42, h = 62 })
    local tile_a = tileview:add_tile(1, 1, "all")
    local tile_b = tileview:add_tile(2, 1, "hor")
    lvgl.label(tile_a, { text = "Tile A", align = "center" })
    lvgl.label(tile_b, { text = "Tile B", align = "center" })
    tileview:set_tile(tile_b)
    local active_tile = tileview:get_active_tile()
    check(active_tile ~= nil, "tileview active tile")
    tileview:set_tile_by_index(1, 1)

    local spans = lvgl.spangroup(root, {
        w = width - 24,
        h = 54,
        mode = "break",
        overflow = "ellipsis",
        indent = 4,
        max_lines = 2,
        spans = { "alpha ", "beta " },
        style = { text_color = "#e5e7eb" },
    })
    local span = spans:add_span("gamma", { text_color = "#38bdf8" })
    check_eq(spans:get_span_count(), 3, "spangroup count")
    span:set_text("gamma-updated")
    check_eq(span:get_text(), "gamma-updated", "span text")
    span:set_style({ text_color = "#facc15" })
    spans:refresh()
    span:delete()
    check_eq(spans:get_span_count(), 2, "spangroup count after span delete")

    box = section(root, "menu / window / msgbox", width - 24)
    local menu = lvgl.menu(box, { w = width - 42, h = 70 })
    menu:set_mode_header("top_fixed")
    menu:set_root_back_button(true)
    local page = menu:page("Main")
    local side_page = menu:page("Side")
    local section_obj = menu:section(page)
    local cont = menu:cont(section_obj)
    lvgl.label(cont, { text = "Menu content" })
    menu:separator(page)
    menu:set_sidebar_page(side_page)
    menu:set_page(page)
    menu:clear_history()

    local win = lvgl.window(root, { w = width - 24, h = 104 })
    local title = win:add_title("Window title")
    check(title ~= nil, "window title object")
    local header_button = win:add_button(nil, 30)
    check(header_button ~= nil, "window header button")
    local header = win:get_header()
    local content = win:get_content()
    check(header ~= nil and content ~= nil, "window header/content")
    lvgl.label(content, { text = "Window content object ok" })

    local msg = lvgl.msgbox(root, {
        w = width - 24,
        title = "Msgbox",
        text = "sync close",
        buttons = { "OK", "Cancel" },
        close_button = true,
    })
    check(msg:add_title("Extra title"), "msgbox add_title")
    check(msg:add_text("Extra text"), "msgbox add_text")
    check(msg:add_footer_button("More"), "msgbox add_footer_button")
    check(msg:add_close_button(), "msgbox add_close_button")

    local async_msg = lvgl.msgbox(root, {
        w = width - 24,
        title = "Async",
        text = "close_async",
        buttons = { "OK" },
        close_button = true,
    })
    async_msg:close_async()
    msg:close()

    -- Options outside a call's documented set are errors; w and h apply on their own.
    local function rejects(fn, needle)
        local call_ok, message = pcall(fn)
        check(not call_ok and tostring(message):find(needle, 1, true),
            "expected error containing " .. needle .. ", got " .. tostring(message))
    end
    rejects(function() lvgl.label(root, { txt = "typo" }) end, "label has unknown option 'txt'")
    rejects(function() lvgl.label(root, { text_color = "#ffffff" }) end, "put style properties inside opts.style")
    rejects(function() lvgl.slider(root, { text = "no" }) end, "slider has unknown option 'text'")
    rejects(function() lvgl.label(root, { [1] = "positional" }) end, "unknown option '1'")
    rejects(function() lvgl.object(root, { w = 0 }) end, "'w' must be positive")
    rejects(function() lvgl.canvas(root, { w = 8 }) end, "both w and h")
    rejects(function() root:set_style({ colour = "#ffffff" }) end, "unknown option or selector 'colour'")
    rejects(function() root:set_flex({ flow = "row", gap = 2 }) end, "flex has unknown option 'gap'")
    local narrow = lvgl.object(root, { w = 211 })
    local short = lvgl.object(root, { h = 187 })

    -- Shared lvgl.style, selectors, style arrays, extended style properties, container, unstyled button.
    local shared_card = lvgl.style({
        bg_color = "#1e293b",
        bg_opa = 255,
        bg_grad_color = "#0f172a",
        bg_grad_dir = "ver",
        bg_main_stop = 20,
        bg_grad_stop = 230,
        border_color = "#38bdf8",
        border_width = 1,
        border_side = { "bottom", "right" },
        radius = 8,
        clip_corner = true,
        shadow_width = 6,
        shadow_color = "#000000",
        shadow_opa = 120,
        shadow_offset_x = 1,
        shadow_offset_y = 2,
        shadow_spread = 1,
        text_decor = "underline",
        line_dash_width = 4,
        line_dash_gap = 2,
    })
    check(shared_card:is_valid(), "shared style valid")
    shared_card:set({ pad = 6 })

    local styled_panel = lvgl.container(root, {
        w = "80%",
        h = "content",
        ext_click_area = 10,
        style = { shared_card, { border_color = "#22c55e" } },
        flex = { flow = "row", main = "space_between", cross = "center" },
    })
    check(not styled_panel:has_flag("clickable"), "container defaults to non-clickable")
    check(styled_panel:set_ext_click_area(12))
    rejects(function() styled_panel:set_ext_click_area(-1) end, "non-negative")
    local clickable_cont = lvgl.container(root, { w = 24, h = 24, on = { clicked = function() end } })
    check(clickable_cont:has_flag("clickable"), "container with on enables clickable")
    clickable_cont:delete()

    -- Color alpha (#RRGGBBAA), implicit cover opa, orthogonal set_style(props_or_map, selector?).
    local alpha_box = lvgl.container(root, {
        w = 32, h = 32,
        style = { bg_color = "#11223380", border_width = 1, border_color = "#445566" },
    })
    alpha_box:set_style({ bg_color = "#11223380", bg_opa = 0 })
    alpha_box:set_style({ main = { radius = 6 }, pressed = { opa = 200 } })
    alpha_box:set_style({ border_color = "#ffffff" }, "focused")
    rejects(function() alpha_box:set_style(shared_card) end, "add_style")
    alpha_box:delete()

    styled_panel:set_flex({ grow = 1 })
    styled_panel:set_flex_grow(0)
    styled_panel:set_width(220)
    styled_panel:set_height(48)

    local btn_unstyled = lvgl.button(styled_panel, {
        text = "Flat",
        unstyled = true,
        w = "content",
        h = 32,
        style = {
            main = { bg_color = "#334155", pad = 6, text_color = "#ffffff" },
            pressed = { bg_color = "#475569" },
            ["checked:disabled"] = { opa = 128 },
        },
    })
    check_eq(btn_unstyled:get_text(), "Flat", "button get_text")
    btn_unstyled:set_text("FlatUpdated")
    check_eq(btn_unstyled:get_text(), "FlatUpdated", "button updated get_text")
    check(btn_unstyled:add_style(shared_card, "focused"))
    check(btn_unstyled:remove_style(shared_card, "focused"))
    check(btn_unstyled:remove_style("pressed"))
    check(btn_unstyled:remove_style_all())

    local state_chk = lvgl.checkbox(root, { text = "Choice", checked = false })
    check_eq(state_chk:get_text(), "Choice", "checkbox get_text")
    check(state_chk:set_state("checked", true))
    check(state_chk:has_state("checked"), "checkbox has_state checked")
    check(state_chk:set_states({ checked = false, disabled = true }))
    check(state_chk:has_state("disabled") and not state_chk:has_state("checked"))

    -- Flex/grid ("2fr"), scroll helpers, geometry & alignment.
    local grid_box = lvgl.container(root, {
        w = 180,
        h = 64,
        grid = { cols = { 40, "1fr", "2fr" }, rows = { 28, "content" } },
    })
    local cell_lbl = lvgl.label(grid_box, {
        text = "Long scrolling ellipsis text sample",
        long_mode = "dot",
        w = 70,
        grid_cell = { col = 2, row = 1, col_align = "stretch", row_align = "center" },
    })
    cell_lbl:set_long_mode("scroll_circular")
    cell_lbl:align_to(btn_unstyled, "bottom_left", 0, 2)
    cell_lbl:center()
    grid_box:update_layout()

    local scroller_box = lvgl.container(root, { w = 120, h = 40, scroll = { dir = "ver", scrollbar = "auto" } })
    local deep_item = lvgl.label(scroller_box, { y = 90, text = "Bottom" })
    scroller_box:scroll_to(0, 30, false)
    scroller_box:scroll_to_x(0, false)
    scroller_box:scroll_to_y(40, false)
    deep_item:scroll_to_view(false, false)
    local sx, sy = scroller_box:get_scroll()
    local ex, ey = scroller_box:get_scroll_end()
    check(type(sx) == "number" and type(sy) == "number" and type(ex) == "number" and type(ey) == "number", "scroll getters")

    -- List button text mutation/read, range widgets, dropdown/roller/textarea/arc/scale.
    local list_w = lvgl.list(root, { w = 180, h = 64 })
    local list_txt = list_w:add_text("Header")
    list_txt:set_text("Header2")
    check_eq(list_txt:get_text(), "Header2", "list_text get_text")
    local list_btn = list_w:add_button("Item 1")
    check_eq(list_btn:get_text(), "Item 1", "list_button get_text")
    list_btn:set_text("Item Renamed")
    check_eq(list_btn:get_text(), "Item Renamed", "list_button set_text")

    local range_slider = lvgl.slider(root, {
        w = 140, h = 16, min = 0, max = 100, mode = "range", start_value = 20, value = 75,
        style = { indicator = { bg_color = "#ec4141" }, knob = { bg_color = "#ffffff" } },
    })
    check_eq(range_slider:get_start_value(), 20, "slider start_value")
    range_slider:set_start_value(30, false)
    check_eq(range_slider:get_start_value(), 30, "slider updated start_value")

    local arc_w = lvgl.arc(root, { w = 60, h = 60, min = 0, max = 100, value = 45, start_angle = 140, end_angle = 40 })
    arc_w:set_angles(135, 45)
    arc_w:set_bg_angles(135, 45)
    arc_w:set_rotation(90)

    local scale_w = lvgl.scale(root, { w = 140, h = 36, min = 0, max = 100, mode = "horizontal_bottom", total_ticks = 5, major_tick_every = 2, label_show = true, text_src = { "0", "50", "100" } })
    scale_w:set_range(10, 90)
    scale_w:set_ticks(9, 4, true)
    scale_w:set_text_src({ "L", "M", "H" })

    local dd = lvgl.dropdown(root, { options = { "One", "Two" }, selected = 1 })
    dd:set_options({ "Alpha", "Beta", "Gamma" })
    dd:set_value(2)
    check_eq(dd:get_value(), 2, "dropdown value")
    check_eq(dd:get_text(), "Beta", "dropdown selected text")

    local rl = lvgl.roller(root, { options = "X\nY\nZ", visible_rows = 2 })
    rl:set_options({ "P", "Q" }, "infinite")
    rl:set_value(2)
    check_eq(rl:get_text(), "Q", "roller selected text")

    local ta = lvgl.textarea(root, { w = 140, h = 36, text = "hi", placeholder = "enter" })
    ta:add_text("!")
    check_eq(ta:get_text(), "hi!", "textarea add_text")
    ta:set_cursor_pos(2)
    ta:delete_char()
    check_eq(ta:get_text(), "h!", "textarea delete_char")
    ta:set_placeholder("type here")
    check_eq(ta:get_password_mode(), false, "textarea default password mode")
    check(ta:set_password_mode(true), "textarea set_password_mode(true)")
    check_eq(ta:get_password_mode(), true, "textarea password mode enabled")
    check(ta:set_password_mode(false), "textarea set_password_mode(false)")
    check_eq(ta:get_password_mode(), false, "textarea password mode disabled")
    local kb = lvgl.keyboard(root, { w = width - 24, h = 90 })
    check(kb:set_textarea(ta), "keyboard set_textarea(ta)")
    check(kb:set_mode("number"), "keyboard set_mode(number)")
    check(kb:set_mode("text_lower"), "keyboard set_mode(text_lower)")
    check(kb:set_textarea(nil), "keyboard set_textarea(nil)")
    rejects(function() kb:set_mode("invalid_mode") end, "invalid")
    rejects(function() kb:set_textarea(root) end, "textarea")

    -- Text measurement.
    local tw, th = lvgl.measure_text("Hello LVGL", { max_width = 120, letter_space = 1, line_space = 2 })
    check(tw > 0 and th > 0, "measure_text positive size")

    -- Animations + completion callback + safe delete during active anim.
    local anim_done = false
    local anim_target = lvgl.container(scr, { x = 0, y = 0, w = 24, h = 24, style = { bg_color = "#ffffff", bg_opa = 255 } })
    anim_target:animate({
        prop = "x",
        from = 0,
        to = 32,
        duration = 30,
        easing = "ease_out",
        on_complete = function() anim_done = true end,
    })
    local cancel_target = lvgl.container(scr, { x = 0, y = 30, w = 24, h = 24 })
    cancel_target:animate({ prop = "opa", from = 255, to = 64, duration = 400, repeat_count = -1 })
    cancel_target:stop_anim("opa")
    cancel_target:animate({ prop = "y", to = 60, duration = 400 })
    cancel_target:delete()

    time.sleep_ms(60)
    lvgl.process_events(0, 16)
    check(anim_done, "animation on_complete should fire")
    anim_target:delete()

    -- Stale handle UAF protection (chart_series / span / shared style after owner delete).
    local temp_chart = lvgl.chart(root, { w = 80, h = 40 })
    local temp_series = temp_chart:add_series("#ff0000")
    temp_chart:delete()
    rejects(function() temp_chart:set_series_values(temp_series, { 1, 2 }) end, "deleted")

    local temp_spans = lvgl.spangroup(root, { w = 80, h = 30 })
    local temp_span = temp_spans:add_span("hello")
    temp_spans:delete()
    rejects(function() temp_span:set_text("world") end, "deleted")

    -- Inspect includes values for bar/slider/dropdown/spinbox.
    scr:load()
    local insp = lvgl.inspect({ max_nodes = 256 })
    local found_w, found_h, found_slider_val = false, false, false
    for _, node in ipairs(insp.nodes) do
        found_w = found_w or node.width == 211
        found_h = found_h or node.height == 187
        if node.type == "slider" and node.value == 75 then
            found_slider_val = true
        end
    end
    check(found_w and found_h, "w or h alone was ignored")
    check(found_slider_val, "inspect should report slider value")

    -- Error/unlock recovery: failing calls leave runtime mutex unlocked for subsequent operations.
    rejects(function() range_slider:set_value("bad") end, "number expected")
    check(range_slider:set_value(50), "mutex stays usable after arg error")

    -- Review regression coverage: event payload, GC-safe copied strings, container click parity, led/scale/bounds, leak paths.
    local dispatched_ok = false
    local click_btn = lvgl.button(scr, {
        text = "Dispatch",
        w = 87,
        h = 32,
        on = {
            clicked = function(ev)
                dispatched_ok = (ev.event == "clicked") and (ev.code == "clicked") and (ev.target ~= nil) and ev.target:is_valid()
            end,
        },
    })
    click_btn:move_background()
    local click_target = nil
    for _, node in ipairs(lvgl.inspect({ max_nodes = 256 }).nodes) do
        if node.type == "button" and node.width == 87 and node.target then
            click_target = node.target
            break
        end
    end
    check(click_target ~= nil, "inspect should return target token for Dispatch button")
    lvgl.dispatch_event({ target = click_target, event = "clicked" })
    lvgl.process_events(0, 16)
    check(dispatched_ok, "event callback receives target, event, and code")
    click_btn:delete()

    local dd_sym = lvgl.dropdown(root, { options = { "A", "B" }, symbol = "SYM_CUSTOM" })
    local ib_sym = lvgl.imagebutton(root, { src = "D:img_rel.bin" })
    ib_sym:set_src("pressed", "D:img_prs.bin", "D:left.bin", "D:right.bin")
    collectgarbage("collect")
    lvgl.process_events(0, 8)
    dd_sym:delete()
    ib_sym:delete()

    local cont_scroll = lvgl.container(root, { w = 40, h = 40 })
    cont_scroll:on("scroll", function() end)
    check(not cont_scroll:has_flag("clickable"), "container scroll listener should not enable clickable")
    cont_scroll:on("clicked", function() end)
    check(cont_scroll:has_flag("clickable"), "container clicked listener should enable clickable")
    cont_scroll:delete()

    local led_default = lvgl.led(root, {})
    local led_off = lvgl.led(root, { lit = false })
    check(led_off:get_brightness() < led_default:get_brightness(), "led lit=false starts dimmer than default on state")
    led_default:delete()
    led_off:delete()
    local led_dim = lvgl.led(root, { lit = true, brightness = 120 })
    check_eq(led_dim:get_brightness(), 120, "led brightness preserved when lit=true")
    led_dim:delete()
    rejects(function() lvgl.led(root, { brightness = 300 }) end, "[0, 255]")
    rejects(function() led:set_brightness(-1) end, "[0, 255]")

    check(root:get_child(-1) ~= nil, "get_child(-1) returns last child")
    check(root:get_child(-9999) == nil, "out-of-range negative get_child returns nil")
    rejects(function() root:get_child(0) end, "cannot be 0")
    rejects(function() scale_w:set_ticks(5, 2, "bad") end, "boolean expected")

    rejects(function() root:remove_style("pressed", "indicator") end, "unexpected argument")
    rejects(function() root:set_style({ [""] = { bg_color = "#112233" } }) end, "unknown option or selector")
    rejects(function() lvgl.container(root, { style = { pressed = { shared_card, bg_color = "#112233" } } }) end, "mix")
    rejects(function() lvgl.label(root, { text = 123 }) end, "must be a string")

    -- Error-path allocation cleanup (verified under LSan).
    rejects(function() lvgl.container(root, { style = { bg_color = "#112233" }, grid = { cols = {} } }) end, "must not be empty")
    rejects(function() lvgl.container(root, { style = { bg_color = "#112233" }, on = { nope = function() end } }) end, "unknown event")
    rejects(function() lvgl.dropdown(root, { style = { bg_color = "#112233" }, options = 123 }) end, "string or table")
    rejects(function() lvgl.calendar(root, { style = { bg_color = "#112233" }, highlighted = { { 2026, 99, 1 } } }) end, "invalid calendar date")
    rejects(function() lvgl.scale(root, { style = { bg_color = "#112233" }, text_src = { 1 } }) end, "must be strings")
    rejects(function() lvgl.buttonmatrix(root, { style = { bg_color = "#112233" }, map = { 1 } }) end, "must be strings")
    local qr = lvgl.qrcode(scr, {
        data = "https://example.org",
        size = 120,
        dark_color = "#112233",
        light_color = "#f8fafc",
        quiet_zone = false,
    })
    qr:update_layout()
    local qw, qh = qr:get_size()
    check_eq(qw, 120, "QR width")
    check_eq(qh, 120, "QR height")
    check(qr:set_data("https://espressif.com"), "qrcode set_data")
    rejects(function() qr:set_data("") end, "data length")
    rejects(function() qr:set_data(123) end, "must be a string")
    qr:delete()

    local qr_small = lvgl.qrcode(scr, { data = "ok", size = 32 })
    rejects(function() qr_small:set_data(string.rep("x", 512)) end, "cannot render")
    qr_small:delete()

    rejects(function() lvgl.qrcode(scr) end, "requires opts.data")
    rejects(function() lvgl.qrcode(scr, {}) end, "requires opts.data")
    rejects(function() lvgl.qrcode(scr, { data = 123 }) end, "must be a string")
    rejects(function() lvgl.qrcode(scr, { data = "" }) end, "data length")
    rejects(function() lvgl.qrcode(scr, { data = "test", size = -1 }) end, "qrcode size")
    rejects(function() lvgl.qrcode(scr, { data = "test", size = 31 }) end, "qrcode size")
    rejects(function() lvgl.qrcode(scr, { data = "test", size = 1025 }) end, "qrcode size")
    rejects(function() lvgl.qrcode(scr, { data = "test", dark_color = "bad" }) end, "dark_color")
    rejects(function() lvgl.qrcode(scr, { data = "test", light_color = "bad" }) end, "light_color")
    rejects(function() lvgl.qrcode(scr, { data = "test", quiet_zone = "yes" }) end, "boolean")
    rejects(function() lvgl.qrcode(scr, { data = string.rep("x", 512), size = 32 }) end, "cannot render")
    rejects(function() lvgl.spinner(root, { anim_ms = 0 }) end, "positive")
    rejects(function() lvgl.chart(root, { point_count = 0 }) end, "positive")
    rejects(function() lvgl.spinbox(root, { step = 0 }) end, "positive")

    shared_card:reset()
    narrow:delete()
    short:delete()

    -- Verify transform styles, style transitions, and transform animations.
    local trans_style = lvgl.style({
        bg_color = "#1e293b",
        translate_x = 4,
        translate_y = -2,
        transform_scale = 280,
        transform_rotation = 150,
        transform_pivot_x = "50%",
        transform_pivot_y = "50%",
        transition = { props = { "bg_color", "transform_scale" }, duration = 120, easing = "ease_in_out" },
    })
    local trans_box = lvgl.container(scr, { w = 40, h = 24, style = trans_style })
    rejects(function() trans_box:set_style({ transition = { props = { "bg_color" }, duration = 50 } }) end, "lvgl.style")
    rejects(function() lvgl.style({ transform_scale = 0 }) end, "positive")
    rejects(function() lvgl.style({ transition = { props = {}, duration = 50 } }) end, "non-empty")
    check(trans_box:animate({ prop = "translate_x", to = 12, duration = 20 }), "animate translate_x")
    check(trans_box:animate({ prop = "transform_scale", to = 256, duration = 20 }), "animate transform_scale")
    check(trans_box:animate({ prop = "transform_rotation", to = 0, duration = 20 }), "animate transform_rotation")
    trans_box:stop_anim()
    trans_box:delete()

    -- Verify custom keyboard map slots, dual-keyboard sync, and validation.
    local kb_map_a = lvgl.keyboard(scr, { w = width - 24, h = 80 })
    local kb_map_b = lvgl.keyboard(scr, { w = width - 24, h = 80 })
    check(kb_map_a:set_map("user_1", { "1", "2", "3", "\n", "OK" }), "keyboard set_map user_1")
    check(kb_map_a:set_mode("user_1"), "keyboard a set_mode user_1")
    check(kb_map_b:set_mode("user_1"), "keyboard b set_mode user_1")
    check(kb_map_a:set_map("user_1", { "A", "B", "\n", "C", "D" }), "keyboard replace user_1 with sibling active")
    kb_map_a:update_layout()
    kb_map_b:update_layout()
    lvgl.process_events(20)
    check(kb_map_a:set_mode("text_lower"), "keyboard a switch back to text_lower")
    check(kb_map_a:set_map("user_1", { "X", "Y", "Z" }), "keyboard replace user_1 while only b uses it")
    kb_map_b:update_layout()
    lvgl.process_events(20)
    rejects(function() kb_map_a:set_map("number", { "1", "2" }) end, "user_1..user_4")
    rejects(function() kb_map_a:set_map("user_2", { "A", "B" }, { 1 }) end, "ctrl_map")
    kb_map_b:delete()
    kb_map_a:delete()

    -- Verify layer_top persistence, inspection/dispatch on layer_top, and animated screen transitions.
    local top_a = lvgl.layer_top()
    local top_b = lvgl.layer_top()
    check(top_a:is_valid() and top_b:is_valid(), "layer_top valid")
    local top_lbl = lvgl.label(top_a, { text = "overlay" })
    local top_btn = lvgl.button(top_a, { w = 48, h = 24, text = "TopBtn" })
    local top_btn_clicked = false
    top_btn:on("clicked", function() top_btn_clicked = true end)
    local top_tree = lvgl.inspect({ max_nodes = 256 })
    local top_btn_tgt
    local top_container_ids = {}
    for _, n in ipairs(top_tree.nodes) do
        if n.parent_id == 0 and n.type == "container" then top_container_ids[n.node_id] = true end
    end
    for _, n in ipairs(top_tree.nodes) do
        if top_container_ids[n.parent_id] and n.type == "button" then top_btn_tgt = n.target end
    end
    check(top_btn_tgt ~= nil, "layer_top button target found in inspect")
    check(lvgl.dispatch_event({ target = top_btn_tgt, event = "clicked" }).status == "accepted", "dispatch layer_top button")
    lvgl.process_events(20)
    check(top_btn_clicked, "layer_top button callback fired")
    local prev_scr = lvgl.create_screen()
    check(prev_scr:load({ type = "move_left", duration = 0 }), "screen load anim move_left")
    rejects(function() prev_scr:load({ type = "fade_in", duration = 0, auto_del = true }) end, "active screen")
    rejects(function() scr:load({ type = "bogus" }) end, "invalid")
    check(scr:load({ type = "fade_in", duration = 0, auto_del = true }), "screen load anim auto_del")
    lvgl.process_events(20)
    check(top_lbl:is_valid() and top_btn:is_valid(), "layer_top child survives screen load")
    top_btn:delete()
    top_lbl:delete()

    -- Verify extended dispatch_event for form widgets (value_changed / ready with value/text).
    local form_scr = lvgl.create_screen()
    local f_sl = lvgl.slider(form_scr, { w = 100, h = 16, min = 0, max = 100, value = 10 })
    local f_sw = lvgl.switch(form_scr, { checked = false })
    local f_ta = lvgl.textarea(form_scr, { w = 120, h = 32, one_line = true })
    local f_got_sl, f_got_sw, f_got_ta = false, false, false
    f_sl:on("value_changed", function() f_got_sl = true end)
    f_sw:on("value_changed", function() f_got_sw = true end)
    f_ta:on("ready", function() f_got_ta = true end)
    check(form_scr:load(), "load form test screen")
    local form_tree = lvgl.inspect({ max_nodes = 32 })
    local sl_tgt, sw_tgt, ta_tgt
    for _, n in ipairs(form_tree.nodes) do
        if n.type == "slider" then sl_tgt = n.target end
        if n.type == "switch" then sw_tgt = n.target end
        if n.type == "textarea" then ta_tgt = n.target end
    end
    check(sl_tgt and sw_tgt and ta_tgt, "form targets found in inspect")
    check(lvgl.dispatch_event({ target = sl_tgt, event = "value_changed", value = 73 }).status == "accepted", "dispatch slider")
    check(lvgl.dispatch_event({ target = sw_tgt, event = "value_changed", value = true }).status == "accepted", "dispatch switch")
    check(lvgl.dispatch_event({ target = ta_tgt, event = "ready", text = "hello-lvgl" }).status == "accepted", "dispatch textarea")
    lvgl.process_events(20)
    check_eq(f_sl:get_value(), 73, "dispatch slider value applied")
    check_eq(f_sw:get_value(), true, "dispatch switch value applied")
    check_eq(f_ta:get_text(), "hello-lvgl", "dispatch textarea text applied")
    check(f_got_sl and f_got_sw and f_got_ta, "dispatch form callbacks fired")
    check(scr:load({ type = "none", duration = 0, auto_del = true }), "restore main screen")

    lvgl.label(root, {
        text = "Full test passed",
        style = { text_color = "#22c55e" },
    })
    -- Automated runs pass hold_rounds=0 to skip the interactive hold.
    local hold_rounds = type(args) == "table" and args.hold_rounds or 120
    print("P2 full test UI is interactive for " .. hold_rounds // 2 .. " seconds")
    for _ = 1, hold_rounds do
        lvgl.process_events(500)
    end
end)

local deinit_ok, deinit_err = pcall(lvgl.deinit)
if not deinit_ok then
    print("lvgl.deinit failed: " .. tostring(deinit_err))
end

local msg_ok, msg_err = pcall(lvgl.msgbox, nil, { title = "After" })
assert(not msg_ok and tostring(msg_err):find("not initialized", 1, true),
    "msgbox(nil) after deinit should reject cleanly, got: " .. tostring(msg_err))

if not ok then
    error(err)
end
