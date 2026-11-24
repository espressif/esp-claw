# Mosaico Modules Lua API

`mosaico_modules` exposes Mosaico expansion-slot discovery to Lua. It reports both slots, validated EEPROM descriptors,
native driver ownership and coalesced module changes. The native manager is shared with Mosaico hardware drivers, so Lua
cannot stop it or claim a slot directly.

## API

### `mosaico_modules.list()`

Returns an array containing the current `left` and `right` slot snapshots.

### `mosaico_modules.get(slot)`

Returns one slot snapshot. `slot` must be `"left"` or `"right"`.

### `mosaico_modules.rescan([slot])`

Requests an asynchronous scan and returns `true`. Omit `slot`, or pass `"all"`, to scan both slots.

### `mosaico_modules.watch([options])`

Creates a watcher. `options.initial` defaults to `true`; when enabled, the watcher first yields one snapshot per slot.
At most four native subscriptions may exist at once.

- `watcher:next([timeout_ms])` returns the next coalesced event. The timeout defaults to `0` and is limited to 60 seconds.
- `watcher:close()` releases the subscription and is idempotent.

Watcher events contain `slot`, `generation`, `initial`, `changes` and `current`. A removal event may also include
`previous_descriptor`. Call `close()` explicitly for deterministic cleanup; `__close` and `__gc` are safety nets.

## Slot snapshot

```lua
{
    slot = "left",
    generation = 12,
    presence = "present",        -- unknown, absent, present
    descriptor_state = "valid", -- unknown, valid, invalid
    owner = "free",              -- free, claimed, restoring
    eeprom_address = 0x50,
    descriptor = {
        type = "interaction",
        type_id = 0x16,
        board_id = 1001,
        board_name = "Mosaico Interaction",
        vendor_id = 1,
        hardware_version = 258,
        software_version = 1,
        flags = 0,
        serial_number = 123456,
        manufacturing = {date = 20261124, batch_number = 7, factory_id = 1},
        parameters = {version = 1, length = 4, data_hex = "01020304"},
    },
}
```

`descriptor` is present only while `descriptor_state` is `valid`. EEPROM parameter bytes use hexadecimal text so Lua
results remain UTF-8 and JSON safe. Hardware failures add `last_error = {code, native}` to the snapshot.

Operational failures return `nil, {code, message}`. Invalid arguments raise a Lua argument error. A watcher timeout is a
normal `nil, {code = "timeout", message = ...}` result.

## Example

```lua
local modules = require("mosaico_modules")

local slots, err = modules.list()
assert(slots, err and err.message)
for _, slot in ipairs(slots) do
    print(slot.slot, slot.presence, slot.descriptor and slot.descriptor.type)
end

local watcher, watch_err = modules.watch({initial = false})
assert(watcher, watch_err and watch_err.message)
local event, next_err = watcher:next(5000)
if event then
    print(event.slot, event.current.presence)
elseif next_err.code ~= "timeout" then
    error(next_err.message)
end
assert(watcher:close())
```
