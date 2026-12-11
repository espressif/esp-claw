# Lua Button

Read GPIO buttons and subscribe to their events through `local button = require("button")`.

## API

| Function | Purpose |
| --- | --- |
| `button.new(gpio_num, active_level?, long_press_ms?, short_press_ms?)` | Create a button handle, or return `nil, err`. |
| `button.on(handle, event, callback)` | Subscribe to a button event; return `true` or `nil, err`. |
| `button.off(handle, event?)` | Remove one or all event subscriptions; return `true` or `nil, err`. |
| `button.dispatch(timeout_ms?)` | Dispatch pending callbacks and return their count. |
| `button.get_key_level(handle)` | Return the current key level. |
| `button.close(handle)` | Close the handle; return `true` or `nil, err`. |

## How to call
- Import it with `local button = require("button")`
- Call `local handle = button.new(gpio_num [, active_level [, long_press_ms [, short_press_ms]]])` to create a button handle
- Call `button.on(handle, event, callback)` to subscribe to a button event
- Supported event names include `press_down`, `press_up`, `press_repeat`, `press_repeat_done`, `single_click`, `double_click`, `multiple_click`, `long_press_start`, `long_press_hold`, `long_press_up`, and `press_end`
- Call `button.off(handle [, event])` to remove a subscription or clear callbacks
- Call `button.dispatch([timeout_ms])` to poll or wait up to `timeout_ms` (default `0`) and dispatch pending button events; handles are also usable as wait sources in `require("wait").any(...)`
- Call `button.get_key_level(handle)` to read the current key level
- Call `button.close(handle)` when the handle is no longer needed

## Return values and events
- `button.new(...)` returns a handle or `nil, err`.
- `button.close(handle)`, `button.on(handle, event, callback)`, and `button.off(handle[, event])` return `true` or `nil, err`.
- `button.dispatch()` returns the number of dispatched callback events.
- Callback events are tables with `handle`, `event`, `repeat_count`, and `pressed_time_ms`.

## Example
```lua
local button = require("button")

local handle = button.new(0, 0)
button.on(handle, "single_click", function(evt)
  print(evt.event, evt.repeat_count)
end)

button.dispatch()
button.close(handle)
```
