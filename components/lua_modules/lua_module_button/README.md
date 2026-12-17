# Lua Button

Discover onboard buttons or open GPIO, ADC, and matrix buttons, wait for clicks/long-presses, and watch events through `local button = require("button")`.

## API

| Function | Purpose |
| --- | --- |
| `button.list()` | Return array of `{ id, name, kind, sub_type?, group?, active_level?, opened, pressed? }`. |
| `button.get(id)` | Return one button descriptor table or `nil, err`. |
| `button.open(config)` | Open a board button or external `gpio`/`adc`/`matrix` button(s); return handle(s) or `nil, err`. |
| `button.wait(filter?, timeout_ms?)` | Wait for one matching event (auto-opens/closes `device` if needed); return `event` or `nil, err`. |
| `button.watch(options?)` | Create a multi-button event watcher (`{ buttons?, events?, queue_size? }`) or `nil, err`. |
| `btn:info()` | Return `{ id, name, kind, group?, active_level?, opened, short_press_ms, long_press_ms }`. |
| `btn:is_pressed()` | Return `true` when pressed, `false` when released, or `nil, err`. |
| `btn:wait(filter?, timeout_ms?)` | Wait for one matching event on `btn` and return `event` or `nil, err`. |
| `btn:watch(options?)` | Create a watcher for `btn` (`{ events?, queue_size? }`); return `watcher` or `nil, err`. |
| `btn:set_timing(opts)` | Update `{ long_press_ms?, short_press_ms? }` at runtime; return `true` or `nil, err`. |
| `btn:close()` | Release the handle (and underlying hardware claim when exclusive); return `true` or `nil, err`. |
| `watcher:next(timeout_ms?)` | Pop or wait up to `timeout_ms` (default `0`); return `event` or `nil, err`. |
| `watcher:drain()` | Non-blocking pop of all queued events as an array. |
| `watcher:stats()` | Return `{ queued, capacity, peak, dropped }`. |
| `watcher:close()` | Unsubscribe and release watcher resources; return `true`. |

Event tables are JSON-safe plain tables: `{ id, name, event, seq, repeat_count, pressed_time_ms, hold_count, timestamp_ms, threshold_ms?, clicks? }`.

Supported `event` names: `press_down`, `press_up`, `press_repeat`, `press_repeat_done`, `single_click`, `double_click`, `multiple_click`, `long_press_start`, `long_press_hold`, `long_press_up`, `press_end`.

## button.open(config)

Pass one configuration table (use `<close>` or call `:close()` when finished):

- Board button: `{ device = "button_boot", long_press_ms?, short_press_ms?, multi_clicks? }`. Multi-button board devices return a table indexed both by `1..N` and by label, with `group:close()` / `<close>`.
- GPIO button: `{ type = "gpio", gpio = 4, name?, active_level?, pull?, power_save?, hys_filter?, long_press_ms?, short_press_ms?, multi_clicks? }`.
  - `active_level`: `0` (default) or `1`. `pull`: `"auto"` (default internal pull for `active_level`) or `"none"`.
  - `long_press_ms`: positive integer or strictly ascending array of up to 4 thresholds in ms (must exceed `short_press_ms`, default `180`).
  - `multi_clicks`: integer or array of up to 4 click counts (for `multiple_click`).
- ADC ladder buttons: `{ type = "adc", unit = 1, channel = 3, name?, buttons = { { name, min_mv, max_mv }, ... }, long_press_ms?, short_press_ms?, multi_clicks? }`. Returns a group table keyed by `1..N` and `name`.
- Matrix keypad: `{ type = "matrix", rows = { ... }, cols = { ... }, labels?, name?, long_press_ms?, short_press_ms?, multi_clicks? }`. Returns a group table keyed by `1..N` and label (`r0c0` by default).

Some backends (`adc`, `matrix`) or chip features may be absent in a firmware build and report `nil, { code = "unavailable", message }`.

## Waiting and multiplexing

- `button.wait(filter?, timeout_ms?)` accepts `timeout_ms` directly or `{ device?, button?, events? }`. When `events` is omitted, it waits for `single_click`, `double_click`, `multiple_click`, or `long_press_start`.
- Watchers integrate directly with `require("wait").any({ watcher, ... }, timeout_ms)` so multiple buttons and timers wake independently without busy polling.
- Both handles and watchers support Lua 5.4 `<close>` and GC cleanup, and wake immediately with job termination when cancelled or past the job deadline.

## Errors and limits

- Invalid argument types, missing required fields, unknown config keys, and operations on closed handles raise Lua errors.
- Operational failures return `nil, { code, message }`, where `code` is `"unavailable"`, `"not_found"`, `"busy"`, `"invalid_argument"`, `"timeout"`, `"closed"`, `"no_memory"`, or `"hardware_error"`.
- A button handle claims exclusive hardware/device ownership for the calling job until `:close()`. Opening the same board device or GPIO from another concurrent job returns `nil, { code = "busy" }`.
- Check board documentation before selecting external GPIOs; avoid strapping, flash/PSRAM, or active bus pins.
- When a watcher queue fills (`queue_size` defaults to `16`, range `4..64`), consecutive `long_press_hold` events coalesce at the tail and droppable repeat/hold events are evicted before terminal click/release events.

## Example

```lua
local button = require("button")

local list = button.list()
if #list > 0 then
    local evt, err = button.wait({ device = list[1].id }, 10000)
    print(evt and evt.event or err.code)
end
```
