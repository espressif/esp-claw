# Lua LVGL Usage Guide

Build LVGL widget interfaces through `local lvgl = require("lvgl")`.

## API

| Function | Purpose |
| --- | --- |
| `lvgl.init(opts?)`, `lvgl.deinit()` | Acquire and release the display runtime. |
| `lvgl.status()`, `lvgl.inspect(opts?)`, `lvgl.screenshot()` | Query runtime status, inspect the active screen, or capture its image. |
| `lvgl.dispatch_event(opts)` | Dispatch a synthetic event to a tracked widget. |
| `lvgl.events()`, `lvgl.process_events(timeout_ms?, max_events?)`, `lvgl.run(opts?)` | Wait for and dispatch queued widget callbacks. |
| `lvgl.screen()`, `lvgl.create_screen()`, `screen:load()` | Get, create, or display a screen. |
| `lvgl.object(parent, opts?)`, `lvgl.container(parent, opts?)`, `lvgl.label(parent, opts?)`, `lvgl.button(parent, opts?)` | Create basic widgets. |
| `lvgl.bar(parent, opts?)`, `lvgl.slider(parent, opts?)`, `lvgl.arc(parent, opts?)`, `lvgl.scale(parent, opts?)` | Create value and scale widgets. |
| `lvgl.checkbox(parent, opts?)`, `lvgl.switch(parent, opts?)`, `lvgl.dropdown(parent, opts?)`, `lvgl.roller(parent, opts?)` | Create selection widgets. |
| `lvgl.keyboard(parent, opts?)`, `lvgl.textarea(parent, opts?)`, `lvgl.list(parent, opts?)`, `lvgl.table(parent, opts?)` | Create text and list widgets. |
| `lvgl.image(parent, opts?)`, `lvgl.line(parent, opts?)`, `lvgl.spinner(parent, opts?)`, `lvgl.eaf(parent, opts?)` | Create image, line, spinner, or animation widgets. |
| `lvgl.buttonmatrix(parent, opts?)`, `lvgl.calendar(parent, opts?)`, `lvgl.canvas(parent, opts?)`, `lvgl.chart(parent, opts?)` | Create matrix, calendar, canvas, or chart widgets. |
| `lvgl.imagebutton(parent, opts?)`, `lvgl.led(parent, opts?)`, `lvgl.menu(parent, opts?)`, `lvgl.msgbox(parent_or_nil, opts?)` | Create interactive or grouped widgets. |
| `lvgl.spangroup(parent, opts?)`, `lvgl.spinbox(parent, opts?)`, `lvgl.tabview(parent, opts?)`, `lvgl.tileview(parent, opts?)`, `lvgl.window(parent, opts?)` | Create advanced layout and input widgets. |
| `obj:set_pos(x, y)`, `obj:get_pos()`, `obj:set_size(w, h)`, `obj:get_size()`, `obj:align(name, x?, y?)` | Position and size any widget. |
| `obj:set_style(opts)`, `obj:set_flex(opts)`, `obj:set_grid(opts)`, `obj:set_grid_cell(opts)`, `obj:set_scroll(opts)` | Style, lay out, and scroll a widget. |
| `obj:add_flag(name)`, `obj:clear_flag(name)`, `obj:move_foreground()` | Change widget flags or stacking order. |
| `obj:on(event, callback)`, `obj:off(handle_or_event?)` | Register or remove callbacks; return a handle or removed count. |
| `obj:is_valid()`, `obj:delete()`, `obj:clean()` | Check a handle or remove a widget and its children. |
| `label:set_text(text)`, `button:set_text(text)`, `checkbox:set_text(text)`, `dropdown:set_text(text)`, `textarea:set_text(text)`, `list_text:set_text(text)`, `list_button:set_text(text)`, `textarea:get_text()` | Set or read widget text. |
| `bar:set_value(v, anim?)`, `slider:set_value(v, anim?)`, `roller:set_value(v, anim?)`, `arc:set_value(v)`, `scale:set_value(v)`, `dropdown:set_value(v)`, `checkbox:set_value(v)`, `switch:set_value(v)`, `spinbox:set_value(v)` | Set a control value. |
| `bar:get_value()`, `slider:get_value()`, `arc:get_value()`, `scale:get_value()`, `dropdown:get_value()`, `roller:get_value()`, `checkbox:get_value()`, `switch:get_value()`, `spinbox:get_value()` | Read a control value. |
| `bar:set_range(min, max)`, `slider:set_range(min, max)`, `arc:set_range(min, max)`, `scale:set_range(min, max)`, `spinbox:set_range(min, max)` | Set a numeric range. |
| `image:set_pixels(source, rect?)`, `image:set_pivot(x, y)`, `image:set_rotation(angle)`, `line:set_points(points)` | Update displayed pixels, image transform, or line points. |
| `list:add_text(text)`, `list:add_button(text, symbol?)`, `table:set_cell(row, col, text)`, `table:get_cell(row, col)` | Add list entries or change table cells. |
| `buttonmatrix:set_map(map)`, `buttonmatrix:set_selected(index)`, `buttonmatrix:get_selected()`, `buttonmatrix:get_button_text(index)`, `buttonmatrix:set_one_checked(bool)` | Configure and inspect matrix buttons. |
| `calendar:set_today(y, m, d)`, `calendar:set_shown(y, m)`, `calendar:set_highlighted(dates)`, `calendar:get_pressed_date()` | Set calendar dates or read the selected date. |
| `canvas:fill_bg(color, opa?)`, `canvas:set_px(x, y, color, opa?)`, `canvas:set_rgb565_data(data, byte_order?)`, `canvas:get_px(x, y)` | Write or read canvas pixels. |
| `chart:add_series(color, axis?)`, `chart:set_type(type)`, `chart:set_point_count(n)`, `chart:set_range(min, max, axis?)` | Configure a chart and its series. |
| `chart:set_next_value(series, value)`, `chart:set_series_values(series, values)`, `chart:refresh()` | Update and redraw chart data. |
| `imagebutton:set_src(state, mid, left?, right?)`, `imagebutton:set_state(state)` | Set image button artwork and state. |
| `led:set_color(color)`, `led:set_brightness(v)`, `led:get_brightness()`, `led:on()`, `led:off()`, `led:toggle()` | Control LED color, brightness, and state. |
| `menu:page(title?)`, `menu:cont(parent)`, `menu:section(page)`, `menu:separator(page)` | Create menu pages and child elements. |
| `menu:set_page(page?)`, `menu:set_sidebar_page(page?)`, `menu:set_mode_header(mode)`, `menu:set_root_back_button(bool)`, `menu:clear_history()` | Navigate and configure the menu. |
| `msgbox:add_title(text)`, `msgbox:add_text(text)`, `msgbox:add_footer_button(text)`, `msgbox:add_close_button()`, `msgbox:close()`, `msgbox:close_async()` | Populate or close a message box. |
| `spangroup:add_span(text, style?)`, `spangroup:get_span_count()`, `spangroup:refresh()`, `span:set_text(text)`, `span:get_text()`, `span:set_style(opts)`, `span:delete()` | Manage styled text spans. |
| `spinbox:set_step(v)`, `spinbox:get_step()`, `spinbox:increment()`, `spinbox:decrement()`, `spinbox:step_next()`, `spinbox:step_prev()` | Change spinbox value or step. |
| `tabview:add_tab(name)`, `tabview:set_active(index, anim?)`, `tabview:get_active()`, `tabview:get_tab_count()`, `tabview:set_tab_text(index, text)` | Create and select tabs. |
| `tileview:add_tile(col, row, dir?)`, `tileview:set_tile(tile, anim?)`, `tileview:set_tile_by_index(col, row, anim?)`, `tileview:get_active_tile()` | Create, select, or inspect tiles. |
| `window:add_title(text)`, `window:add_button(icon?, width?)`, `window:get_header()`, `window:get_content()` | Add window controls or access its regions. |
| `anim:set_src(path)`, `anim:set_src_data(binary_string)`, `anim:restart()`, `anim:pause()`, `anim:resume()`, `anim:is_loaded()` | Load and control an EAF animation. |
| `anim:get_total_frames()`, `anim:get_current_frame()`, `anim:set_loop_count(n)`, `anim:get_loop_count()`, `anim:set_loop_enabled(boolean)`, `anim:get_loop_enabled()`, `anim:set_frame_delay(ms)`, `anim:get_frame_delay()` | Inspect or configure animation timing and looping. |
| `lvgl.font_load(path?, opts?)`, `lvgl.set_default_font(font_or_nil)`, `font:set_size(px)`, `font:is_valid()`, `font:delete()` | Load, apply, resize, or release a font. |
| `lvgl.demos()`, `lvgl.demo(name)` | List or run available demos. |
| `lvgl.SYMBOL` | Map icon names to text symbols. |

## LVGL or display

`lvgl` and `display` complement each other; a job uses one of them to own the screen.

| Building | Use |
| --- | --- |
| Widgets, forms, settings, lists, scrolling, keyboards | `lvgl` |
| Games, animations, gauges, charts, data visualization, camera overlays | `display` |
| A widget interface with a custom-drawn area | `lvgl` owns the screen; draw the area into a `display.OffscreenCanvas` and show it with `picture:set_pixels(canvas)` |

The `display` README shows a complete example of a slider driving a gauge drawn on an OffscreenCanvas.

## Core Rules

- Import the module with `local lvgl = require("lvgl")`.
- Call `lvgl.init([opts])` before creating screens or widgets.
- All widget operations are userdata methods. Use `btn:set_text("OK")`, not `lvgl.set_text(btn, "OK")`.
- Only one Lua script can own the LVGL runtime at a time. Do not use `display.open(...)` and `lvgl.init(...)` together; `display.OffscreenCanvas` objects work alongside LVGL.
- Call `lvgl.deinit()` when finished using the UI. Job termination triggers automatic module cleanup; do not rely on code after `lvgl.run()` or `pcall` for required cleanup.
- Object handles become invalid after `obj:delete()`, after a parent object is deleted, or after `lvgl.deinit()`.
- After registering events, call `lvgl.run()` or repeatedly call `lvgl.process_events(...)`; otherwise Lua callbacks will not run.

## Minimal Example

```lua
local lvgl = require("lvgl")

lvgl.init({
    buffer_lines = 40,
    tick_ms = 5,
    task_period_ms = 10,
})

local scr = lvgl.create_screen()
scr:set_style({ bg_color = "#101820" })

local label = lvgl.label(scr, {
    text = "LVGL from Lua",
    align = "top_mid",
    y = 20,
    text_color = "#ffffff",
})

local btn = lvgl.button(scr, {
    text = "OK",
    align = "center",
    w = 120,
    h = 44,
    bg_color = "#2f80ed",
    text_color = "#ffffff",
})

btn:on("clicked", function()
    label:set_text("clicked")
end)

scr:load()
lvgl.run()
-- Job termination releases LVGL through native module cleanup.
```

## Init And Deinit

```text
lvgl.init([opts]) -> true
```

Common `opts`:
- `buffer_lines`: draw buffer height in lines, default `40`
- `tick_ms`: LVGL tick period, default `5`
- `task_period_ms`: LVGL handler task period, default `10`

Shutdown:

```text
lvgl.deinit() -> true
```

## Agent inspection, screenshots and test events

`lvgl.status()` returns `{initialized,owner_job_id,width,height,snapshot_supported}`
without claiming a display. This device-wide occupancy query does not grant
permission to inspect or change that UI. Before initialization, support for the
physical board remains unknown; module registration alone is not a hardware probe.

`lvgl.inspect({max_nodes=64}?)` returns `{nodes,truncated}` for the active Lua
screen. Nodes contain `node_id`, `parent_id` (0 for the root), `type`, `text`,
`x/y/width/height`, `hidden`, `disabled`, `checked`, and `text_truncated`.
Label text is bounded to 159 UTF-8 bytes. Traversal is limited to 1–256 nodes
and 16 child levels, with truncation reported explicitly. Layout is updated
before inspection. Lua-created/tracked widgets also have an opaque `target`
token; internal native children may have no token. Tokens become invalid when
the object is deleted or the UI runtime is replaced; node indices are only
positions in that inspection result.

`lvgl.screenshot()` renders the active application screen into a `BGR3`
`image.frame` and returns it, or `nil,detail`. It captures the application's
LVGL scene, not physical scanout. Firmware without
snapshot support returns `not_supported`; screens above
1920 × 1080 total pixels return `too_large`. The frame (`width * height * 3`
bytes) lives in PSRAM outside the job memory budget; release it with `<close>`.
Save it with `image.save_file(path, frame)`, where `.jpg` gives a compact JPEG
and `.png` a lossless PNG; either file can be passed to
`llm_inspect.inspect_image` when that module is available.

UI lock acquisition has a timeout; rendering checks cancellation before and
after the native renderer, which cannot be preempted mid-call. Inspection never
allocates Lua tables while holding UI locks.

`lvgl.dispatch_event({target=...,event="clicked"|"pressed"|"released"})` dispatches
an explicitly synthetic widget event. It returns `{status="accepted",synthetic=true}`;
the owning UI job executes queued Lua callbacks when it calls `process_events`
or `run`. Callbacks receive `{synthetic=boolean}` and may ignore it. Coalesced
events report synthetic=true if any coalesced event was synthetic. Hidden, disabled, deleted or inactive-screen
targets fail. This tests event handling, not touch hit-testing or pointer physics,
and it does not simulate all widget state changes normally driven by an input
device. Observe the resulting tree/screenshot rather than assuming completion.

All three APIs can be called from the UI job or another job in the same runtime
with existing job-management authority for the UI owner. Ordinary model/MCP jobs
from other sessions are refused; trusted service/router/console callers retain
their existing authority. Diagnostics do not transfer display ownership. Event
draining and subscription changes remain restricted to the owning UI VM. Errors
return `nil,{code,message}`; malformed arguments can raise. Do not replay an
event automatically after an uncertain result. See `examples/lvgl_feedback.lua`.

## Touch Input

The board's LCD touch device is connected automatically. After `lvgl.init(...)`, widgets receive touch events without registering an input handle.

## Event Loop

An interactive Job can wait for LVGL together with other event sources using `require("wait").any({lvgl.events(), ...})` or `thread.ipc.wait({"lvgl", watch})`. On readiness, call `lvgl.process_events(0, 8)` to dispatch up to eight queued callbacks on the owning VM. A queued event keeps the LVGL source ready until drained. The callback event field `queue_latency_us` measures the interval from enqueue to dispatch. Background Apps and their workers cannot acquire a display.

Register callbacks with `obj:on(event, callback)`:

```lua
local handle = btn:on("clicked", function()
    print("clicked")
end)
```

Remove callbacks:

```lua
btn:off(handle)      -- -> removed_count
btn:off("clicked")  -- -> removed_count
btn:off()           -- -> removed_count
```

Supported event names:

`clicked`, `pressed`, `released`, `long_pressed`, `value_changed`,
`focused`, `defocused`, `ready`, `cancel`

Drive the event loop:

```text
lvgl.run([{ period_ms = 200 }])
```

Or:

```lua
while true do
    lvgl.process_events(50) -- -> processed_count
    -- run other periodic Lua-side work here
end
```

`lvgl.process_events([timeout_ms = 0])` treats negative timeouts as `0`. Event callbacks receive no arguments; ordinary callback errors are logged and event dispatch continues. Both `lvgl.run()` and `lvgl.process_events()` raise the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) when the job is cancelled or its deadline passes, including during callbacks.

## Widget Constructors

All constructors follow the same basic shape:

```lua
local obj = lvgl.widget(parent, opts) -- -> object userdata
```

Basic widgets:

- `lvgl.object(parent, opts)`
- `lvgl.container(parent, opts)`
- `lvgl.label(parent, opts)`
- `lvgl.button(parent, { text = "OK" })`
- `lvgl.bar(parent, { min = 0, max = 100, value = 50 })`
- `lvgl.slider(parent, { min = 0, max = 100, value = 50 })`
- `lvgl.arc(parent, { min = 0, max = 100, value = 50 })`
- `lvgl.scale(parent, { min = 0, max = 100 })`
- `lvgl.checkbox(parent, { text = "Enable", checked = true })`
- `lvgl.switch(parent, { checked = true })`
- `lvgl.dropdown(parent, { options = {"A", "B"}, selected = 1 })`
- `lvgl.roller(parent, { options = {"A", "B"}, selected = 1 })`
- `lvgl.keyboard(parent, { mode = "text_lower", textarea = textarea })`; docks to the bottom of `parent` unless `x`/`y` or `align` are given
- `lvgl.textarea(parent, { text = "..." })`
- `lvgl.list(parent, opts)`
- `lvgl.table(parent, { rows = 2, cols = 2 })`
- `lvgl.image(parent, { src = "<your/path/image.bin>" })`
- `lvgl.line(parent, { points = {{x=0,y=0}, {x=20,y=20}} })`
- `lvgl.spinner(parent, { anim_ms = 1000, arc_sweep = 60 })`
- `lvgl.buttonmatrix(parent, { map = {"1", "2", "\n", "3"}, one_checked = true })`
- `lvgl.calendar(parent, { today = {2026, 5, 15}, shown = {2026, 5}, highlighted = {{2026, 5, 15}} })`
- `lvgl.canvas(parent, { w = 80, h = 40, color_format = "rgb565" })`
- `lvgl.chart(parent, { type = "line", point_count = 10, min = 0, max = 100, update_mode = "shift" })`
- `lvgl.imagebutton(parent, { src = "<your/path/image.bin>" })`
- `lvgl.led(parent, { color = "#00ff00", brightness = 180, on = true })`
- `lvgl.menu(parent, opts)`
- `lvgl.msgbox(parent_or_nil, { title = "...", text = "...", buttons = {"OK"}, close_button = true })`
- `lvgl.spangroup(parent, { mode = "break", overflow = "ellipsis", spans = {"A", "B"} })`
- `lvgl.spinbox(parent, { min = 0, max = 100, value = 10, step = 1 })`
- `lvgl.tabview(parent, { tab_bar_position = "top", tab_bar_size = 36 })`
- `lvgl.tileview(parent, opts)`
- `lvgl.window(parent, opts)`
- `lvgl.eaf(parent, { src = "<your/path/anim.eaf>", loop_count = -1, loop_enabled = true })`

Lua index convention:
- dropdown/roller selected indexes are 1-based
- table rows and columns are 1-based
- buttonmatrix selected indexes are 1-based
- tabview active indexes are 1-based
- tileview `col` and `row` are 1-based

Widget-specific `opts`, accepted in addition to the common options below:

- `label`, `button`: `text`
- `bar`, `slider`: `min`, `max`, `value`
- `image`: `src`
- `line`: `points`, `y_invert`
- `arc`: `min`, `max`, `value`, `start_angle`, `end_angle`, `bg_start_angle`, `bg_end_angle`, `rotation`, `mode`
- `spinner`: `anim_ms`, `arc_sweep`
- `scale`: `min`, `max`, `mode`, `total_ticks`, `major_tick_every`, `label_show`, `angle_range`, `rotation`
- `checkbox`: `text`, `checked`
- `switch`: `checked`
- `dropdown`: `text`, `options`, `selected`, `dir`, `symbol`
- `roller`: `options`, `selected`, `mode`, `visible_rows`
- `keyboard`: `mode`, `popovers`, `textarea`
- `textarea`: `text`, `placeholder`, `one_line`, `password`, `max_length`, `accepted_chars`
- `table`: `rows`, `cols`, `cells`, `column_widths`
- `buttonmatrix`: `map`, `one_checked`
- `calendar`: `today`, `shown`, `highlighted`, `day_names`
- `canvas`: `color_format`; give both `w` and `h` to allocate its pixel buffer
- `chart`: `type`, `point_count`, `min`, `max`, `update_mode`
- `imagebutton`: `src`
- `led`: `color`, `brightness`, `on`
- `msgbox`: `title`, `text`, `buttons`, `close_button`
- `spangroup`: `mode`, `overflow`, `indent`, `max_lines`, `spans`
- `spinbox`: `min`, `max`, `value`, `step`, `digit_count`, `dec_point_pos`, `rollover`
- `tabview`: `tab_bar_position`, `tab_bar_size`
- `eaf`: `src`, `src_data`, `loop_count`, `loop_enabled`, `frame_delay`

## Common Options

Every widget constructor accepts:

- Position and size: `x`, `y`, `w`, `h`, `align`. Without `align`, `x`/`y` are measured from the parent's top-left; with `align`, they are offsets from that anchor. `obj:set_pos(x, y)` keeps the current anchor. `w` and `h` apply independently and must be positive.
- Style: `bg_color`, `text_color`, `border_color`, `bg_opa`, `opa`,
  `radius`, `border_width`, `pad`, `pad_row`, `pad_column`,
  `line_color`, `line_width`, `arc_width`, `font`
- Text alignment inside the widget: `text_align = "auto" | "left" | "center" | "right"`. It only shows on widgets wider than their text, e.g. labels created with a `w`; `align` moves the whole widget instead.

Every options table, including those of `lvgl.init`, `lvgl.run`, `lvgl.font_load`, `lvgl.inspect`, `lvgl.dispatch_event`, `set_style`, `set_flex`, `set_grid`, `set_grid_cell`, `set_scroll`, and `span:set_style`, accepts only its documented keys; any other key raises an error naming it.

Colors can be strings or numbers:

```lua
bg_color = "#2f80ed"
text_color = 0xffffff
```

## Fonts

`lvgl.init()` does not load a font. Load a font explicitly, then apply it to individual controls or set it as the default:

```lua
local lvgl = require("lvgl")

local font = lvgl.font_load({ size = 24, cache_size = 128 })
lvgl.set_default_font(font)
label:set_style({ font = font })
```

- `lvgl.font_load([path][, { size = 16, cache_size = ... }])` -> font handle
- `lvgl.set_default_font(font | nil)` -> true; applies to the current root screen and subsequently created screens
- `font:set_size(px)` -> true
- `font:is_valid()` -> boolean
- `font:delete()` -> true

Without `path`, `lvgl.font_load()` uses `fonts/NotoSansSC-Regular-sub.ttf`. Passing `nil` to `lvgl.set_default_font()` restores the built-in font. An explicit `font` style on a control overrides the default font.

## Symbols

`lvgl.SYMBOL` maps icon names to UTF-8 strings that can be used in any label, button or list text. The default system font contains every entry; other fonts may render them as blanks.

```lua
lvgl.label(parent, { text = lvgl.SYMBOL.WIFI .. " Connected", font = font })
lvgl.button(parent, { text = lvgl.SYMBOL.SNOWFLAKE .. " Cool", font = font })
```

- LVGL symbols use the `LV_SYMBOL_*` name without the prefix: `OK`, `CLOSE`, `HOME`, `SETTINGS`, `WIFI`, `BLUETOOTH`, `BATTERY_FULL`, `PLAY`, `PAUSE`, `VOLUME_MAX`, `LEFT`, `RIGHT`, `UP`, `DOWN`, `PLUS`, `MINUS`, `REFRESH`, `TRASH`, `WARNING`, `BULLET`, and the rest of `lv_symbol_def.h`.
- Extended FontAwesome 5 icons use the FontAwesome name in upper case with `-` replaced by `_`. Groups: home and climate (`SNOWFLAKE`, `SUN`, `MOON`, `WIND`, `FIRE`, `WATER`, `TEMPERATURE_HIGH`, `TEMPERATURE_LOW`, `LIGHTBULB`, `PLUG`, `TOGGLE_ON`, `LOCK`, `DOOR_OPEN`, `TV`), weather (`CLOUD`, `CLOUD_SUN`, `CLOUD_RAIN`, `UMBRELLA`), devices and network (`ROBOT`, `MICROPHONE`, `HEADPHONES`, `SERVER`, `MICROCHIP`, `ETHERNET`, `QRCODE`, `SYNC_ALT`), communication (`COMMENT`, `COMMENTS`, `PAPER_PLANE`, `USER`, `USERS`, `HEART`, `STAR`, `THUMBS_UP`), emotions (`SMILE`, `LAUGH`, `MEH`, `FROWN`, `SAD_TEAR`, `ANGRY`), time (`CLOCK`, `STOPWATCH`, `CALENDAR_ALT`, `HISTORY`), status (`INFO_CIRCLE`, `CHECK_CIRCLE`, `TIMES_CIRCLE`, `QUESTION_CIRCLE`, `SEARCH`, `ELLIPSIS_H`), navigation (`ARROW_UP`, `ANGLE_LEFT`, `CARET_DOWN`, `MAP_MARKER_ALT`, `COMPASS`), store (`STORE`, `SHOPPING_CART`, `BOX_OPEN`, `PUZZLE_PIECE`, `ROCKET`) and travel and nature (`CAR`, `PLANE`, `LEAF`, `TREE`, `CAT`, `DOG`). The full list is `tools/font_subset/fa_icons.txt`.
- Iterate `pairs(lvgl.SYMBOL)` to list every available name at runtime.

## EAF Animation

EAF playback is exposed as an LVGL object:

```lua
local anim = lvgl.eaf(scr, {
    src = "<your/path/idle.eaf>",
    align = "center",
    loop_count = -1,
    loop_enabled = true,
    frame_delay = 100,
})

if anim:is_loaded() then
    anim:pause()
    anim:resume()
end
```

Methods:
- `anim:set_src(path)`
- `anim:set_src_data(binary_string)`
- `anim:restart()`, `anim:pause()`, `anim:resume()`
- `anim:is_loaded()`
- `anim:get_total_frames()`, `anim:get_current_frame()`
- `anim:set_loop_count(n)`, `anim:get_loop_count()`
- `anim:set_loop_enabled(boolean)`, `anim:get_loop_enabled()`
- `anim:set_frame_delay(ms)`, `anim:get_frame_delay()`

Use either `src` or `src_data` when creating an EAF object.

## Common Methods

All LVGL object userdata supports:

- Methods that change object state return `true` on success unless another return value is shown.
- `obj:set_pos(x, y)`
- `obj:get_pos()` -> `x, y`
- `obj:set_size(w, h)`
- `obj:get_size()` -> `w, h`
- `obj:align(name[, x, y])`
- `obj:is_valid()` -> boolean
- `obj:set_style(opts)`
- `obj:set_flex(opts)`
- `obj:set_grid(opts)`
- `obj:set_grid_cell(opts)`
- `obj:set_scroll(opts)`
- `obj:on(event, callback)` -> handle
- `obj:off([handle_or_event])` -> removed_count
- `obj:delete()`
- `obj:clean()`

Screen helpers:
- `lvgl.screen()` -> active screen object
- `lvgl.create_screen()` -> screen object

Common `align` names:

`top_left`, `top_mid`, `top`, `top_right`, `bottom_left`, `bottom_mid`,
`bottom`, `bottom_right`, `left_mid`, `left`, `right_mid`, `right`,
`center`, `centre`, `default`

## Object Flags And Order

- `obj:add_flag(name)` / `obj:clear_flag(name)` -> true. Supported names: `CLICKABLE`, `PRESS_LOCK`, `SCROLLABLE`, `HIDDEN` (case-sensitive).
- `obj:move_foreground()` -> true. Moves the object above its siblings; screens have no parent and raise an error.

Use `PRESS_LOCK` on hold controls to keep receiving release events when a finger leaves the control. Clear `CLICKABLE` on decorative widgets so they do not intercept touches. `HIDDEN` disables drawing and hit testing without deleting the object. These methods raise errors for unsupported flags or invalid/deleted handles.

## Layout And Scrolling

Flex:

```lua
obj:set_flex({
    flow = "column",
    main = "start",
    cross = "center",
    track = "start",
})
```

`flow`: `row`, `column`, `row_wrap`, `row_reverse`, `row_wrap_reverse`,
`column_wrap`, `column_reverse`, `column_wrap_reverse`

`main/cross/track`: `start`, `center`, `end`, `space_between`,
`space_around`, `space_evenly`

Grid:

```lua
obj:set_grid({
    cols = {"fr", "fr"},
    rows = {"content", 40},
    col_align = "stretch",
    row_align = "start",
})
```

Grid cell:

```lua
obj:set_grid_cell({
    col = 1,
    row = 1,
    col_span = 1,
    row_span = 1,
    col_align = "stretch",
    row_align = "stretch",
})
```

Scroll:

```lua
obj:set_scroll({
    dir = "ver",
    scrollbar = "auto",
    snap_x = "none",
    snap_y = "none",
})
```

`dir`: `none`, `left`, `right`, `top`, `bottom`, `hor`, `ver`, `all`

`scrollbar`: `auto`, `off`, `on`, `active`

`snap_x/snap_y`: `none`, `start`, `end`, `center`

## Type-Specific Methods

Basic methods:

- `label/button/checkbox/dropdown/textarea/list_text/list_button:set_text(text)`
- `bar/slider/roller:set_value(v[, anim])`
- `arc/scale/dropdown/checkbox/switch/spinbox:set_value(v)`
- `bar/slider/arc/scale/dropdown/roller/checkbox/switch/spinbox:get_value()`
- `bar/slider/arc/scale/spinbox:set_range(min, max)`
- `screen:load()`
- `image:set_pixels(source[, { x, y, w, h }])` -> true
- `image:set_pivot(x, y)` -> true
- `image:set_rotation(angle)` -> true
- `line:set_points({{x=0,y=0}, {x=20,y=20}, ...})` -> true
- `list:add_text(text)` -> `list_text`
- `list:add_button(text[, symbol])` -> `list_button`
- `table:set_cell(row, col, text)`
- `table:get_cell(row, col)` -> string
- `buttonmatrix:set_map(map)`
- `buttonmatrix:set_selected(index)`
- `buttonmatrix:get_selected()` -> index or nil
- `buttonmatrix:get_button_text(index)` -> string
- `buttonmatrix:set_one_checked(bool)`
- `calendar:set_today(y, m, d)`
- `calendar:set_shown(y, m)`
- `calendar:set_highlighted({{y,m,d}, ...})`
- `calendar:get_pressed_date()` -> `{ year = y, month = m, day = d }` or nil
- `canvas:fill_bg(color[, opa])`
- `canvas:set_px(x, y, color[, opa])`
- `canvas:set_rgb565_data(data[, byte_order])`
- `canvas:get_px(x, y)` -> `{r, g, b, a}`
- `chart:add_series(color[, axis])` -> series handle
- `chart:set_type(type)`
- `chart:set_point_count(n)`
- `chart:set_range(min, max[, axis])`
- `chart:set_next_value(series, value)`
- `chart:set_series_values(series, values)`
- `chart:refresh()`
- `imagebutton:set_src(state, mid[, left, right])`
- `imagebutton:set_state(state)`
- `led:set_color(color)`
- `led:set_brightness(v)`
- `led:get_brightness()` -> integer
- `led:on()`, `led:off()`, `led:toggle()`
- `menu:page([title])` -> page
- `menu:cont(parent)` -> cont
- `menu:section(page)` -> section
- `menu:separator(page)` -> separator
- `menu:set_page([page])`
- `menu:set_sidebar_page([page])`
- `menu:set_mode_header(mode)`
- `menu:set_root_back_button(bool)`
- `menu:clear_history()`
- `msgbox:add_title(text)` -> msgbox_child
- `msgbox:add_text(text)` -> msgbox_child
- `msgbox:add_footer_button(text)` -> msgbox_child
- `msgbox:add_close_button()` -> msgbox_child
- `msgbox:close()`
- `msgbox:close_async()`
- `spangroup:add_span(text[, style])` -> span handle
- `spangroup:get_span_count()` -> integer
- `spangroup:refresh()`
- `span:set_text(text)`
- `span:get_text()` -> string
- `span:set_style(opts)`
- `span:delete()`
- `spinbox:set_step(v)`
- `spinbox:get_step()` -> integer
- `spinbox:increment()`
- `spinbox:decrement()`
- `spinbox:step_next()`
- `spinbox:step_prev()`
- `tabview:add_tab(name)` -> tab page
- `tabview:set_active(index[, anim])`
- `tabview:get_active()` -> index
- `tabview:get_tab_count()` -> integer
- `tabview:set_tab_text(index, text)`
- `tileview:add_tile(col, row[, dir])` -> tile
- `tileview:set_tile(tile[, anim])`
- `tileview:set_tile_by_index(col, row[, anim])`
- `tileview:get_active_tile()` -> tile or nil
- `window:add_title(text)` -> label
- `window:add_button([icon[, width]])` -> button
- `window:get_header()` -> object
- `window:get_content()` -> object

`span:set_style(opts)` applies style options through the owning `spangroup`.

- `canvas.color_format`: `rgb565`, `rgb888`, `xrgb8888`, `argb8888`, `native`
- `chart.type`: `none`, `line`, `curve`, `bar`, `stacked`, `scatter`
- `chart.update_mode`: `shift`, `circular`
- `chart` axis: `primary_y`, `y`, `secondary_y`, `primary_x`, `x`, `secondary_x`
- `imagebutton` state: `released`, `pressed`, `disabled`,
  `checked_released`, `checked_pressed`, `checked_disabled`
- `spangroup.mode`: `fixed`, `expand`, `break`
- `spangroup.overflow`: `clip`, `ellipsis`
- `menu` header mode: `top_fixed`, `top_unfixed`, `bottom_fixed`
- Direction values: `none`, `left`, `right`, `top`, `bottom`, `hor`, `ver`, `all`

## Demos

- `lvgl.demos()` -> `{name, ...}`
- `lvgl.demo(name)` -> `true`

`lvgl.demo(name)` requires an initialized LVGL runtime. Available demo names depend on firmware LVGL demo build flags.

## Pixel Images And Dynamic Lines

`image:set_pixels(source[, rect])` copies a `display.OffscreenCanvas` or an `image.frame` into the image; the source may be closed or redrawn right after the call. `rgb565` canvases and `RGBP` frames are stored as LVGL RGB565, `rgb888` canvases and `BGR3` frames as RGB888, and `argb8888` canvases as premultiplied ARGB8888, so their transparency composites over the widgets below. Frames in any other format raise an error; convert them first with `image.convert(frame, image.RGB565)`.

Without `rect`, the whole image is replaced. The buffer is reused when the size and format match the current image and allocated otherwise. With `rect` (`{ x, y, w, h }` in source pixels; omitted fields extend to the source's edge), only that area is copied into the current image and only that part of the widget is redrawn. This never allocates and raises an error unless the current image came from `set_pixels` with the same size and format. To animate a custom area inside an LVGL interface, upload the canvas once, then redraw it each frame and call `set_pixels(canvas, changed_rect)`; see `examples/lvgl_canvas_chart.lua`.

To show pixels generated as a Lua string, draw them into a canvas with `canvas:getContext("2d"):blit(0, 0, bytes, { width = w, height = h, format = "rgb565" })` and upload the canvas.

Errors leave the current image intact.

`set_rotation(angle)` accepts an integer in tenths of a degree, clockwise, normalized modulo 3600. `set_pivot(x, y)` uses pixel coordinates. Pivot and line coordinates must be integers in `[-32768, 32767]`. Image rotation requires firmware draw support for its color format.

Use `image` to load and convert a JPEG before displaying it:

```lua
local image = require("image")
local source <close> = image.load_file(path)
local cover <close> = image.resize(source, { width = 148, height = 148, format = image.RGB565 })
local picture = lvgl.image(scr, { w = 148, h = 148 })
picture:set_pixels(cover)
picture:set_pivot(74, 74)
picture:set_rotation(450)
```

Line construction and `set_points()` accept 2–1024 point tables; omitted coordinates default to zero. Invalid arguments leave the previous line unchanged and raise a Lua error. Calls on deleted objects also raise an error.

## Limitations

- Encoder and keypad input are not available.
- Some widgets and demos depend on LVGL `LV_USE_*` build flags; disabled entries raise a Lua error such as `not enabled in firmware`.
- `lvgl.font_load(...)` requires LVGL `tiny_ttf` support.
- Image decoders and general filesystem setup are not wrapped.
- Constructor `src` and `imagebutton:set_src(...)` pass string sources to LVGL; loading them depends on firmware FS/decoder setup. `image:set_pixels` bypasses file decoding.
- Canvas supports background fill, pixel read/write, and RGB565 pixel uploads. Advanced drawing layers are not available.
- Chart cursors and other advanced chart APIs are not wrapped.
- Span and chart series handles support only their documented methods, not general widget methods such as `set_pos`.
- Non-ASCII text rendering depends on either firmware-enabled fonts or a
  runtime TTF font applied with `font`.
