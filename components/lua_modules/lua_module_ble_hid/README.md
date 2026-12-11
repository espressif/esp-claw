# Lua BLE HID

`local ble_hid = require("ble_hid")` exposes the device as a composite BLE HID peripheral with media, keyboard, and mouse input reports; `local actions = require("ble_hid_actions")` provides reusable action helpers.

## API

| Function | Purpose |
| --- | --- |
| `ble_hid.init(opts?)` | Initialize BLE HID with an optional advertised name. |
| `ble_hid.start(opts?)` | Start HID advertising. |
| `ble_hid.status()` | Return connection, advertising, bonding, and readiness state. |
| `ble_hid.describe()` | Return report IDs and text input limits. |
| `ble_hid.media(key, gesture?)` | Send a media control report. |
| `ble_hid.key(key)` | Press and release one keyboard key. |
| `ble_hid.combo(key_or_modifier, ...)` | Press a keyboard shortcut. |
| `ble_hid.text(text)` | Type printable ASCII on a US keyboard layout. |
| `ble_hid.mouse_move(dx, dy, wheel?, pan?)` | Move the pointer and optionally scroll. |
| `ble_hid.mouse_scroll(wheel, pan?)` | Scroll vertically or horizontally. |
| `ble_hid.mouse_button(button, gesture?)` | Click, press, or release a mouse button. |
| `ble_hid.release_all()` | Release held keys and buttons. |
| `ble_hid.stop()` | Stop advertising. |
| `ble_hid.deinit()` | Shut down BLE HID. |
| `actions.normalize_action(action)` | Return a normalized action copy or `nil, err`. |
| `actions.validate_action(action)` | Validate and normalize an action or return `nil, err`. |
| `actions.is_implemented(action_type)` | Report whether an action type can run. |
| `actions.action_types()` | Return sorted known action type names. |
| `actions.run(action)` | Validate and send an action or return `nil, err`. |

## How to call
- Import it with `local ble_hid = require("ble_hid")`
- Call `ble_hid.init([{ name = "esp-claw-hid" }])` before advertising or sending reports
- Call `ble_hid.start([{ name = "esp-claw-hid" }])` to start HID advertising
- Pair from the host operating system Bluetooth settings with the advertised name
- Call `ble_hid.status()` to read `{ initialized, advertising, connected, encrypted, notify_enabled, bonded, ready }`
- Call `ble_hid.describe()` to read report ids and text input limits
- Call `ble_hid.media(key [, gesture])` to send a Consumer Control report
- Call `ble_hid.key(key)` to press and release one keyboard key
- Call `ble_hid.combo(key_or_modifier, ...)` to press a shortcut such as `CTRL+C`
- Call `ble_hid.text(text)` to type printable ASCII text on a US keyboard layout
- Call `ble_hid.mouse_move(dx, dy [, wheel [, pan]])` to move the mouse
- Call `ble_hid.mouse_scroll(wheel [, pan])` to scroll vertically or horizontally
- Call `ble_hid.mouse_button(button [, gesture])` to click, press, or release a mouse button
- Call `ble_hid.release_all()` before stopping or after interrupted pointer/key actions
- Call `ble_hid.stop()` to stop advertising, and `ble_hid.deinit()` to shut down BLE HID

`init` and `start` accept an optional `name` field. The name length must be 29
bytes or less. The default name is `esp-claw-hid`.

## Example
```lua
local ble_hid = require("ble_hid")

local ok, err = ble_hid.init({ name = "esp-claw-hid" })
if not ok then
    error(err)
end

ok, err = ble_hid.start({ name = "esp-claw-hid" })
if not ok then
    error(err)
end

print("Pair with esp-claw-hid from the host Bluetooth settings")

local status = ble_hid.status()
print("connected:", status.connected, "bonded:", status.bonded)

ble_hid.media("play_pause")
ble_hid.media("volume_up")
ble_hid.key("ENTER")
ble_hid.combo("CTRL", "C")
ble_hid.text("hello")
ble_hid.mouse_move(20, 0)
ble_hid.mouse_button("left", "click")
ble_hid.mouse_scroll(-3, 0)

ble_hid.release_all()
ble_hid.stop()
ble_hid.deinit()
```

## Supported Input

Media keys:
- `volume_up`
- `volume_down`
- `play_pause`
- `next_track`
- `previous_track`
- `mute`

Media gestures:
- `single`
- `double`
- `long`

Keyboard keys include:
- `A` through `Z`
- `0` through `9`
- `ENTER`, `ESC`, `BACKSPACE`, `TAB`, `SPACE`
- `MINUS`, `EQUAL`, `LEFT_BRACKET`, `RIGHT_BRACKET`, `BACKSLASH`
- `SEMICOLON`, `QUOTE`, `GRAVE`, `COMMA`, `PERIOD`, `SLASH`
- `CAPS_LOCK`, `F1` through `F12`
- `PRINT_SCREEN`, `SCROLL_LOCK`, `PAUSE`, `INSERT`, `HOME`
- `PAGE_UP`, `DELETE`, `END`, `PAGE_DOWN`
- `RIGHT`, `LEFT`, `DOWN`, `UP`

Keyboard modifiers for `combo`:
- `CTRL`, `CONTROL`
- `SHIFT`
- `ALT`, `OPTION`
- `GUI`, `COMMAND`, `CMD`, `META`
- `RIGHT_CTRL`, `RIGHT_SHIFT`, `RIGHT_ALT`, `RIGHT_GUI`

Mouse buttons:
- `left`
- `right`
- `middle`

Mouse button gestures:
- `click`
- `down`
- `up`

`ble_hid.text(text)` simulates basic ASCII on a standard US keyboard layout. It
supports letters, digits, common printable punctuation, space, newline, and tab.
It does not support Unicode, IME input, emoji, dead keys, or non-US layout
correction.

## Return Values

Most operations return `true` on success. Runtime failures return `nil, err`.
Argument validation errors raise Lua errors.

Typical failures are:
- `HID not initialized`: call `ble_hid.init()` first
- `not connected`: pair and connect from the host before sending reports
- `unsupported ...`: use one of the supported key, modifier, media, button, or gesture names

## Introspection

`ble_hid.describe()` returns:
- `consumer_report_id`
- `keyboard_report_id`
- `mouse_report_id`
- `text_scope`
- `text_unicode`
