# Lua LVGL Usage Guide

Build LVGL widget interfaces through `local lvgl = require("lvgl")`.

## API

| Function | Purpose |
| --- | --- |
| `lvgl.init(opts?)`, `lvgl.deinit()` | Acquire and release the display runtime. |
| `lvgl.status()`, `lvgl.inspect(opts?)`, `lvgl.screenshot()` | Query status, inspect the active screen and `layer_top()`, or capture the screen image. |
| `lvgl.dispatch_event(opts)` | Dispatch a synthetic event (`clicked`, `pressed`, `released`, `value_changed`, `ready`, `cancel`) with optional `value` or `text`. |
| `lvgl.events()`, `lvgl.process_events(timeout_ms?, max_events?)`, `lvgl.run(opts?)` | Wait for and dispatch queued widget and animation callbacks. |
| `lvgl.screen()`, `lvgl.create_screen()`, `lvgl.layer_top()`, `screen:load(anim_opts?)` | Get, create, or load a screen (optionally animated), or get the session-owned top overlay container. |
| `lvgl.style(props?)`, `style:set(props)`, `style:reset()`, `style:is_valid()` | Create and update reusable shared style objects. |
| `lvgl.object(p, opts?)`, `lvgl.container(p, opts?)`, `lvgl.label(p, opts?)`, `lvgl.button(p, opts?)` | Create base, unstyled layout container, label, and button widgets. |
| `lvgl.bar(p, opts?)`, `lvgl.slider(p, opts?)`, `lvgl.arc(p, opts?)`, `lvgl.scale(p, opts?)` | Create progress, slider, arc, and scale widgets. |
| `lvgl.checkbox(p, opts?)`, `lvgl.switch(p, opts?)`, `lvgl.dropdown(p, opts?)`, `lvgl.roller(p, opts?)` | Create boolean and option selector widgets. |
| `lvgl.keyboard(p, opts?)`, `lvgl.textarea(p, opts?)`, `lvgl.list(p, opts?)`, `lvgl.table(p, opts?)` | Create keyboard, text input, list, and table widgets. |
| `lvgl.image(p, opts?)`, `lvgl.line(p, opts?)`, `lvgl.spinner(p, opts?)`, `lvgl.eaf(p, opts?)` | Create image, line, spinner, and EAF animation widgets. |
| `lvgl.qrcode(p, opts)` | Create a QR code widget (`data`, optional `size`, `dark_color`, `light_color`, `quiet_zone`). Requires `LV_USE_QRCODE`. |
| `lvgl.buttonmatrix(p, opts?)`, `lvgl.calendar(p, opts?)`, `lvgl.canvas(p, opts?)`, `lvgl.chart(p, opts?)` | Create matrix, calendar, canvas, and chart widgets. |
| `lvgl.imagebutton(p, opts?)`, `lvgl.led(p, opts?)`, `lvgl.menu(p, opts?)`, `lvgl.msgbox(p_or_nil, opts?)` | Create interactive image button, LED, menu, and modal widgets. |
| `lvgl.spangroup(p, opts?)`, `lvgl.spinbox(p, opts?)`, `lvgl.tabview(p, opts?)`, `lvgl.tileview(p, opts?)`, `lvgl.window(p, opts?)` | Create rich-text, numeric spinbox, tab, tile, and window widgets. |
| `obj:set_pos(x, y)`, `obj:get_pos()`, `obj:set_size(w, h)`, `obj:set_width(w)`, `obj:set_height(h)`, `obj:get_size()`, `obj:set_ext_click_area(px)` | Position, size (`px`, `"content"`, `"<N>%"`), and touch hit area. |
| `obj:align(align, x?, y?)`, `obj:align_to(base, align, x?, y?)`, `obj:center()`, `obj:update_layout()` | Align relative to parent/sibling and refresh layout geometry. |
| `obj:set_style(props_or_map, sel?)`, `obj:add_style(style, sel?)`, `obj:remove_style(...)`, `obj:remove_style_all()` | Set local inline styles or attach/remove shared `lvgl.style` objects. |
| `obj:set_flex(opts)`, `obj:set_flex_grow(n)`, `obj:set_grid(opts)`, `obj:set_grid_cell(opts)` | Configure Flex and Grid layouts (`"fr"`, `"<N>fr"`, `"content"`). |
| `obj:set_scroll(opts)`, `obj:scroll_to(x, y, anim?)`, `obj:scroll_to_x(x, anim?)`, `obj:scroll_to_y(y, anim?)`, `obj:scroll_to_view(anim?, rec?)`, `obj:get_scroll()`, `obj:get_scroll_end()` | Configure scrolling, scroll programmatically, or read scroll offset. |
| `obj:set_flag(name, bool)`, `obj:set_flags(t)`, `obj:has_flag(name)`, `obj:set_state(name, bool)`, `obj:set_states(t)`, `obj:has_state(name)` | Set or inspect widget flags and states (`snake_case`). |
| `obj:move_foreground()`, `obj:move_background()`, `obj:move_to_index(i)`, `obj:get_parent()`, `obj:get_child_count()`, `obj:get_child(i)` | Adjust z-order and traverse parent/children (1-based). |
| `obj:animate(opts)`, `obj:stop_anim(prop?)` | Animate geometry, opacity, value, image, or scroll properties. |
| `obj:on(event, cb)`, `obj:off(handle_or_event?)`, `obj:is_valid()`, `obj:delete()`, `obj:clean()` | Subscribe/unsubscribe events and manage widget lifecycle. |
| `obj:set_text(s)`, `obj:get_text()`, `label:set_long_mode(m)`, `textarea:add_text(s)`, `textarea:delete_char()`, `textarea:set_cursor_pos(i)`, `textarea:set_placeholder(s)`, `textarea:set_password_mode(b)`, `textarea:get_password_mode()`, `keyboard:set_textarea(ta_or_nil)`, `keyboard:set_mode(m)`, `keyboard:set_map(mode, map, ctrl_map?)` | Read or update widget text, wrapping, textarea cursor/password mode, and keyboard target/mode/custom user map. |
| `obj:set_value(v, anim?)`, `obj:get_value()`, `bar/slider:set_start_value(v, anim?)`, `bar/slider:get_start_value()`, `obj:set_range(min, max)` | Read and set values, start values, and ranges. |
| `arc:set_angles(s, e)`, `arc:set_bg_angles(s, e)`, `arc:set_rotation(deg)`, `dropdown/roller:set_options(opts)`, `scale:set_ticks(tot, major, show?)`, `scale:set_text_src(t)` | Configure arc angles, selector options, and scale ticks. |
| `image:set_pixels(src, rect?)`, `image:set_pivot(x, y)`, `image:set_rotation(deg10)`, `image:set_scale(s)`, `image:set_scale_x(s)`, `image:set_scale_y(s)`, `image:set_antialias(b)`, `image:set_inner_align(m)`, `line:set_points(pts)` | Update image pixels/transform and line geometry. |
| `list:add_text(s)`, `list:add_button(s, sym?)`, `table:set_cell(r, c, s)`, `table:get_cell(r, c)`, `buttonmatrix:*`, `calendar:*`, `canvas:*`, `chart:*`, `imagebutton:*`, `led:*`, `menu:*`, `msgbox:*`, `spangroup:*`, `span:*`, `spinbox:*`, `tabview:*`, `tileview:*`, `window:*`, `eaf:*` | Widget-specific helper methods detailed below. |
| `lvgl.font_load(path?, opts?)`, `lvgl.set_default_font(font_or_nil)`, `lvgl.measure_text(text, opts?)`, `font:set_size(px)`, `font:set_fallback(f)`, `font:measure(text, opts?)`, `font:is_valid()`, `font:delete()` | Load TTF fonts, configure fallbacks, and measure rendered text. |
| `lvgl.demos()`, `lvgl.demo(name)`, `lvgl.SYMBOL` | Run built-in LVGL demos or access FontAwesome symbols. |

## Core Rules

- Import with `local lvgl = require("lvgl")` and call `lvgl.init([opts])` before creating screens, styles, or widgets.
- `lvgl.init({bg_color = "#092D38"})` sets the initial screen's opaque background before its first refresh. Use `"#RRGGBB"` or an integer from `0` to `0xFFFFFF`. Omit it to keep the theme default. Screens created later have their own styles.
- All widget, style, font, span, and event handles become invalid after deletion or `lvgl.deinit()`; clean up UI state with `<close>` or `pcall`.
- Only one Lua script can own LVGL at a time. `display.open(...)` cannot run concurrently with LVGL, while `display.OffscreenCanvas` works alongside LVGL via `image:set_pixels(canvas)`.
- Call `lvgl.run([opts])` or `lvgl.process_events([timeout_ms, max_events])` so queued widget events and animation `on_complete` callbacks execute.

## Common Widget Options

Every widget constructor `lvgl.<widget>(parent, opts?)` separates geometry/layout/events from styles (put all style properties such as `text_color`, `text_align`, `bg_color` inside `style = { ... }`, never at top level):

- **Geometry & Hit Area**:
  - `x`, `y` (integer pixels, offsets when `align` is set).
  - `w`, `h` (`integer` px, `"content"`, or `"<N>%"` e.g. `"50%"`).
  - `align`: `"top_left"`, `"top_mid"`, `"top_right"`, `"bottom_left"`, `"bottom_mid"`, `"bottom_right"`, `"left_mid"`, `"right_mid"`, `"center"`.
  - `ext_click_area`: non-negative integer px expanding touch hit-testing beyond widget bounds.
- **Styling (`opts.style`)**:
  - A `lvgl.style` object (`style = card_style`),
  - A style property table (`style = { bg_color = "#1e202b", radius = 8 }`),
  - A mixed array applied in order (`style = { card_style, { bg_color = "#ec4141" } }`),
  - A selector map (`style = { main = { bg_color = "#222" }, ["indicator:checked"] = { bg_color = "#43e98b" }, ["pressed"] = { opa = 200 } }`).
- **Layout & Scroll**: `flex`, `grid`, `grid_cell`, `scroll` (`{ dir = "ver"|"hor"|"all"|"none", scrollbar = "auto"|"on"|"off"|"active" }`, not `{ y = true }`).
- **Flags, States & Events**: `flags = { hidden = false, clickable = true, ... }`, `states = { checked = true }`, `on = { clicked = fn, value_changed = fn }`.

## Styling & Selectors

### Style Object (`lvgl.style`)

- `lvgl.style(props?) -> style` creates a reusable shared style valid until `lvgl.deinit()`.
- `style:set(props)` updates properties on the shared style; widgets referencing it reflect changes automatically.
- `style:reset()` clears all properties on the shared style.
- `obj:set_style(props_or_map, selector?)` writes local inline styles (accepts a property table with optional `selector` `"part"`, `"state"`, or `"part:state1:state2"`, or a `{ [selector] = props }` map).
- `obj:add_style(style, selector?)` attaches a shared `lvgl.style` to the widget (defaults to `"main"`).
- `obj:remove_style(selector_or_style?, selector?)` removes a shared `lvgl.style` and/or local properties matching a selector (`"any"` matches all parts/states).
- `obj:remove_style_all()` removes all styles from the widget.

### Selector Syntax

Selectors combine an optional LVGL part with zero or more states joined by `:`:
- **Parts**: `"main"`, `"scrollbar"`, `"indicator"`, `"knob"`, `"selected"`, `"items"`, `"cursor"`, `"custom_first"` (plus `"any"` when calling `remove_style`).
- **States**: `"default"`, `"checked"`, `"focused"`, `"focus_key"`, `"edited"`, `"hovered"`, `"pressed"`, `"scrolled"`, `"disabled"` (plus `"any"` when calling `remove_style`).
- **Examples**: `"pressed"`, `"indicator"`, `"indicator:checked"`, `"knob:pressed"`, `"main:checked:disabled"`.

### Style Properties

| Group | Properties |
| --- | --- |
| Background | `bg_color`, `bg_opa` (0..255), `bg_grad_color`, `bg_grad_dir` (`"none"`, `"hor"`, `"ver"`), `bg_main_stop` (0..255), `bg_grad_stop` (0..255), `opa` (0..255) |
| Shape & Border | `radius`, `clip_corner` (bool), `border_color`, `border_width`, `border_opa`, `border_side` (`"none"`, `"full"`, `"top"`, `"bottom"`, `"left"`, `"right"`, `"internal"`, or array `{"bottom", "right"}`) |
| Spacing & Size | `pad`, `pad_top`, `pad_bottom`, `pad_left`, `pad_right`, `pad_row`, `pad_column`, `w`, `h`, `min_width`, `max_width`, `min_height`, `max_height` |
| Shadow & Outline | `shadow_width`, `shadow_color`, `shadow_opa`, `shadow_offset_x`, `shadow_offset_y`, `shadow_spread`, `outline_width`, `outline_color`, `outline_opa`, `outline_pad` |
| Text | `text_color`, `text_opa`, `text_align` (`"auto"`, `"left"`, `"center"`, `"right"`), `text_line_space`, `text_letter_space`, `text_decor` (`"none"`, `"underline"`, `"strikethrough"`, or array), `font` |
| Line, Arc & Image | `line_color`, `line_width`, `line_opa`, `line_rounded`, `line_dash_width`, `line_dash_gap`, `arc_color`, `arc_width`, `arc_opa`, `arc_rounded`, `image_opa`, `image_recolor`, `image_recolor_opa` |
| Transform & Transition | `translate_x`, `translate_y`, `transform_scale` (256 = 1x, sets X and Y), `transform_rotation` (0.1 deg), `transform_pivot_x`, `transform_pivot_y`; `transition = { props = {...}, duration?, delay?, easing? }` (shared `lvgl.style` only, up to 8 expanded LVGL props) |

Colors accept a `0xRRGGBB` integer, `"#RRGGBB"`, or (for style color properties with opacity) `"#RRGGBBAA"`. Setting `bg_color`, `border_color`, `shadow_color`, `outline_color`, `image_recolor`, or positive `border_width` without an explicit `*_opa` defaults its opacity to `255` (or the alpha byte from `"#RRGGBBAA"`), including incremental `set_style`/`style:set` updates and state selectors; pass `#RRGGBBAA` or explicit `*_opa` to preserve transparency. Sizes accept integer px, `"content"`, or `"<N>%"`.

## Layout, Scroll, Flags & Tree

### Flex & Grid

- `obj:set_flex(opts)` updates only the fields provided in `opts` (`flow`, `main`, `cross`, `track`, `grow`).
  - `flow`: `"row"`, `"column"`, `"row_wrap"`, `"row_reverse"`, `"row_wrap_reverse"`, `"column_wrap"`, `"column_reverse"`, `"column_wrap_reverse"`.
  - `main`, `cross`, `track`: `"start"`, `"end"`, `"center"`, `"space_evenly"`, `"space_around"`, `"space_between"`.
  - `grow`: integer `0..255` (also `obj:set_flex_grow(n)`).
- `obj:set_grid({ cols = {...}, rows = {...}, col_align?, row_align? })` sets grid tracks (`px`, `"content"`, `"fr"`, `"<N>fr"`).
- `obj:set_grid_cell({ col = 1, row = 1, col_span?, row_span?, col_align?, row_align? })` places a child into 1-based grid cells (`start`, `center`, `end`, `stretch`).

### Scroll

- `obj:set_scroll(opts)` updates `dir` (`"none"`, `"all"`, `"hor"`, `"ver"`, `"left"`, `"right"`, `"top"`, `"bottom"`), `scrollbar` (`"off"`, `"on"`, `"active"`, `"auto"`), `snap_x`, and `snap_y` (`"none"`, `"start"`, `"center"`, `"end"`). Passing `dir` automatically syncs the `"scrollable"` flag unless `dir == "none"`.
- `obj:scroll_to(x, y, anim?)`, `obj:scroll_to_x(x, anim?)`, `obj:scroll_to_y(y, anim?)`, `obj:scroll_to_view(anim?, recursive?)`.
- `obj:get_scroll() -> x, y` and `obj:get_scroll_end() -> x, y`.

### Flags, States & Widget Tree

- `obj:set_flag(name, bool)`, `obj:set_flags({ [name] = bool })`, `obj:has_flag(name) -> bool`:
  `"hidden"`, `"clickable"`, `"click_focusable"`, `"checkable"`, `"scrollable"`, `"scroll_elastic"`, `"scroll_momentum"`, `"scroll_one"`, `"scroll_chain_hor"`, `"scroll_chain_ver"`, `"floating"`, `"ignore_layout"`, `"snappable"`, `"press_lock"`, `"event_bubble"`, `"gesture_bubble"`, `"overflow_visible"`.
- `obj:set_state(name, bool)`, `obj:set_states({ [name] = bool })`, `obj:has_state(name) -> bool`:
  `"checked"`, `"disabled"`, `"focused"`, `"focus_key"`, `"edited"`, `"hovered"`, `"pressed"`, `"scrolled"`.
- `obj:move_foreground()`, `obj:move_background()`, `obj:move_to_index(i)` (1-based child index).
- `obj:get_parent() -> parent_or_nil`, `obj:get_child_count() -> n`, `obj:get_child(i) -> child_or_nil` (1-based or negative from end).
- `obj:align(align, x?, y?)`, `obj:align_to(base, align, x?, y?)`, `obj:center()`, `obj:update_layout()`.

## Animations

`obj:animate(opts)` runs a native LVGL animation:
- Required: `prop`, `to`, `duration` (ms > 0).
- `prop`: `"x"`, `"y"`, `"width"`, `"height"`, `"opa"`, `"bg_opa"`, `"value"`, `"image_rotation"`, `"image_scale"`, `"scroll_x"`, `"scroll_y"`, `"translate_x"`, `"translate_y"`, `"transform_scale"`, `"transform_rotation"`.
- Optional: `from` (defaults to current value), `delay`, `easing` (`"linear"`, `"ease_in"`, `"ease_out"`, `"ease_in_out"`, `"overshoot"`, `"bounce"`), `repeat_count` (`>=1` or `-1` for infinite), `repeat_delay`, `reverse_duration`, `reverse_delay`, `on_complete` (function queued on completion).
- `obj:stop_anim(prop?)` stops one animated property or all animations on `obj`.

## Events & Event Loop

- `obj:on(event, callback) -> handle` and `obj:off(handle_or_event?) -> removed_count`.
- Event names: `"clicked"`, `"short_clicked"`, `"pressed"`, `"pressing"`, `"press_lost"`, `"released"`, `"long_pressed"`, `"long_pressed_repeat"`, `"value_changed"`, `"focused"`, `"defocused"`, `"ready"`, `"cancel"`, `"scroll_begin"`, `"scroll"`, `"scroll_end"`, `"gesture"`.
- Callback argument table: `{ target?, code = event_name, event = event_name, synthetic = bool, queue_latency_us = number, x?, y?, gesture_dir? }`. `x`/`y` give the pointer coordinates on pointer events; `gesture_dir` gives `"left"`, `"right"`, `"top"`, `"bottom"`, or `"none"` on `"gesture"`.
- `lvgl.events()` returns an event wait handle for `thread.ipc.wait(...)`.
- `lvgl.process_events(timeout_ms?, max_events?) -> count` dispatches queued events (`timeout_ms` defaults to `0`, wait `<=60000`).
- `lvgl.run(opts?)` runs the event loop until stop is requested (`period_ms` optional, default `200`).

## Fonts & Text Measurement

- `lvgl.font_load(path?, opts?) -> font`: loads a TTF file (`"fonts/NotoSansSC-Regular-sub.ttf"` by default when `path` is omitted) with `opts = { size = 16, cache_size = 128 }`.
- `lvgl.set_default_font(font_or_nil)` sets the default font applied to subsequently created screens and widgets.
- `font:set_size(px)`, `font:is_valid()`, `font:delete()` (do not delete a font still referenced by live widgets or shared styles).
- `font:set_fallback(fallback_or_nil)` sets another loaded `font` or `"builtin"` as fallback (`nil` clears fallback); cycles are rejected.
- `font:measure(text, opts?) -> w, h` and `lvgl.measure_text(text, opts?) -> w, h`: compute rendered bounding box with optional `{ max_width, letter_space, line_space }`.

## Widgets Reference

- `lvgl.container(p, opts?)`: unstyled, transparent, non-scrollable, non-clickable container (`clickable` is enabled automatically when binding pointer/click events via `opts.on` or `obj:on(...)`, unless cleared via `flags = { clickable = false }`).
- `lvgl.button(p, { text?, unstyled?, ... })`: pass `unstyled = true` to strip default theme styling (`set_text`, `get_text`).
- `lvgl.label(p, { text?, long_mode?, ... })`: `long_mode` is `"wrap"`, `"dot"`, `"scroll"`, `"scroll_circular"`, or `"clip"` (`set_text`, `get_text`, `set_long_mode`).
- `lvgl.bar` / `lvgl.slider(p, { min?, max?, value?, start_value?, mode?, ... })`: `mode` `"normal"`, `"symmetrical"`, `"range"` (`set_value(v, anim?)`, `get_value()`, `set_start_value(v, anim?)`, `get_start_value()`, `set_range(min, max)`).
- `lvgl.arc(p, { min?, max?, value?, start_angle?, end_angle?, bg_start_angle?, bg_end_angle?, rotation?, mode?, ... })`: `set_value`, `get_value`, `set_range`, `set_angles`, `set_bg_angles`, `set_rotation`.
- `lvgl.scale(p, { min?, max?, mode?, total_ticks?, major_tick_every?, label_show?, angle_range?, rotation?, text_src?, ... })`: `set_range(min, max)`, `set_ticks(total, major_every, label_show?)`, `set_text_src(labels)`.
- `lvgl.checkbox(p, { text?, checked?, ... })`: `set_text`, `get_text`, `set_value`, `get_value`.
- `lvgl.switch(p, { checked?, ... })`: `set_value`, `get_value`.
- `lvgl.dropdown(p, { text?, options?, selected?, dir?, symbol?, ... })`: 1-based index; `set_text`, `get_text`, `set_value`, `get_value`, `set_options`.
- `lvgl.roller(p, { options?, mode?, selected?, visible_rows?, ... })`: 1-based index; `get_text`, `set_value`, `get_value`, `set_options`.
- `lvgl.keyboard(p, { mode?, popovers?, textarea?, ... })`, `lvgl.textarea(p, { text?, placeholder?, one_line?, password?, max_length?, accepted_chars?, ... })`: `set_text`, `get_text`, `add_text`, `delete_char`, `set_cursor_pos`, `set_placeholder`.
- `lvgl.image(p, { src?, rotation?, scale?, pivot?, inner_align?, antialias?, ... })`: `set_pixels(canvas_or_frame, rect?)`, `set_pivot(x, y)`, `set_rotation(deg10)`, `set_scale(s)`, `set_scale_x(s)`, `set_scale_y(s)`, `set_antialias(b)`, `set_inner_align(mode)`.
  - `set_pixels` copies a `display.OffscreenCanvas` or an `image.frame` in RGB565 (`RGBP`), BGR888 (`BGR3`), RGB888 (`RGB3`) or RGBA8888 (`RGBA`) format. It preserves the alpha channel of a transparent PNG. Convert other frames first, e.g. `local pixels <close> = image.convert(frame, image.RGB565)`.
- `lvgl.line(p, { points, y_invert?, ... })`: `set_points({ {x=.., y=..}, ... })`.
- `lvgl.qrcode(p, { data, size?, dark_color?, light_color?, quiet_zone?, ... })`: renders a square QR code (`size` in `32..1024` px, default `LV_DPI_DEF`; `quiet_zone` defaults to `true`); update in place with `qr:set_data(data)`.
- `lvgl.list`, `lvgl.table`, `lvgl.canvas`, `lvgl.chart`, `lvgl.calendar`, `lvgl.buttonmatrix`, `lvgl.imagebutton` (`set_button_state`), `lvgl.led` (`color`, `brightness`, `lit`; `turn_on`, `turn_off`, `toggle`), `lvgl.menu`, `lvgl.msgbox`, `lvgl.spangroup`, `lvgl.spinbox`, `lvgl.tabview`, `lvgl.tileview`, `lvgl.window`, `lvgl.eaf` (`src` or `src_data` binary bytes, `loop_count`, `loop_enabled`, `frame_delay`).

## Diagnostics & Inspection

- `lvgl.status() -> { initialized, owner_job_id, width, height, snapshot_supported }`.
- `lvgl.inspect(opts?) -> { truncated, nodes }` where each node includes `{ node_id, parent_id, x, y, width, height, hidden, disabled, checked, text_truncated, type, text, value?, target? }`. `opts = { max_nodes = 64 }`.
- `lvgl.screenshot() -> frame` (requires `snapshot_supported`, release with `frame:release()` or `<close>`).
- `screen:load(anim_opts?)`: `anim_opts = { type?, duration?, delay?, auto_del? }` where `type` is `"none"`, `"over_left"`, `"over_right"`, `"over_top"`, `"over_bottom"`, `"move_left"`, `"move_right"`, `"move_top"`, `"move_bottom"`, `"fade_in"`, or `"fade_out"`; `duration` defaults to `250` ms. `auto_del = true` cannot be used on the currently active screen.
- `lvgl.layer_top()`: returns a session-owned full-screen transparent overlay container that persists across `screen:load(...)` transitions and is cleaned up on `lvgl.deinit()`.
- `keyboard:set_map(mode, map, ctrl_map?)`: assigns a custom map to `"user_1"`..`"user_4"` (shared across keyboards, matching LVGL 9) and resets safely on `lvgl.deinit()`.
- `lvgl.dispatch_event({ target, event, value?, text? })` dispatches `"clicked"`, `"pressed"`, `"released"`, `"value_changed"`, `"ready"`, or `"cancel"` to an inspected `target` on the active screen or `lvgl.layer_top()`. Optional `value` updates `bar`/`slider`/`arc`/`switch`/`checkbox`/`dropdown`/`roller` and optional `text` updates `textarea` before emitting the event.

## Minimal Example

```lua
local lvgl = require("lvgl")

lvgl.init()
local scr = lvgl.create_screen()
scr:set_style({ bg_color = "#101820" })

local card_style = lvgl.style({
    bg_color = "#1b2430",
    radius = 12,
    pad = 12,
    border_width = 1,
    border_color = "#334155",
})

local card = lvgl.container(scr, {
    align = "center", w = "80%", h = "content",
    style = card_style,
    flex = { flow = "column", main = "center", cross = "center" },
})

local title = lvgl.label(card, { text = "Ready", style = { text_color = "#f8fafc" } })
lvgl.button(card, {
    text = "Toggle",
    style = { main = { bg_color = "#2f80ed" }, pressed = { bg_color = "#1d4ed8" } },
    on = { clicked = function() title:set_text("Clicked") end },
})

scr:load()
lvgl.run()
```
