# Lua Knob

Use `local knob = require("knob")` to read a rotary encoder and handle its events.

## API

| Function | Purpose |
| --- | --- |
| `knob.new(gpio_a, gpio_b, default_direction?)` | Create a knob handle, or return `nil, err`. |
| `knob.on(handle, event, callback)` | Subscribe to an event; return `true` or `nil, err`. |
| `knob.off(handle, event?)` | Remove one or all callbacks; return `true` or `nil, err`. |
| `knob.dispatch(timeout_ms?)` | Dispatch pending events; return the number dispatched. |
| `knob.get_count(handle)` | Return the current count as an integer. |
| `knob.clear_count(handle)` | Reset the count to zero; return `true` or `nil, err`. |
| `knob.close(handle)` | Release the knob handle; return `true` or `nil, err`. |

## How to call
- Import it with `local knob = require("knob")`
- Call `local handle = knob.new(gpio_a, gpio_b [, default_direction])` to create a knob handle
  - `gpio_a` and `gpio_b` are the two encoder signal pins
  - `default_direction`: 0 = positive increase (default), 1 = negative increase
- Call `knob.on(handle, event, callback)` to subscribe to a knob event
- Supported event names: `"left"`, `"right"`, `"h_lim"`, `"l_lim"`, `"zero"`
- Call `knob.off(handle [, event])` to remove a subscription or clear all callbacks
- Call `knob.dispatch([timeout_ms])` to poll or wait up to `timeout_ms` (default `0`) and dispatch pending knob events; handles are also usable as wait sources in `require("wait").any(...)`
- Call `knob.get_count(handle)` to read the current count value
- Call `knob.clear_count(handle)` to reset count to zero
- Call `knob.close(handle)` when the handle is no longer needed

## Return values and events
- `knob.new(...)` returns a handle or `nil, err`.
- `knob.close(handle)`, `knob.clear_count(handle)`, `knob.on(handle, event, callback)`, and `knob.off(handle[, event])` return `true` or `nil, err`.
- `knob.get_count(handle)` returns the current count as an integer.
- `knob.dispatch()` returns the number of dispatched callback events.
- Callback events are tables with `event` and `count`.

## Events
| Event    | Description                    |
|----------|--------------------------------|
| `left`   | Rotated counter-clockwise      |
| `right`  | Rotated clockwise              |
| `h_lim`  | Count reached maximum limit    |
| `l_lim`  | Count reached minimum limit    |
| `zero`   | Count returned to zero         |

## Example
```lua
local knob = require("knob")

local handle = knob.new(48, 47)
knob.on(handle, "left", function(evt)
  print("left, count=" .. tostring(evt.count))
end)
knob.on(handle, "right", function(evt)
  print("right, count=" .. tostring(evt.count))
end)

knob.dispatch()
knob.close(handle)
```
