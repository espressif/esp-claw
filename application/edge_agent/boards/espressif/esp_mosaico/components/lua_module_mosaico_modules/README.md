# Mosaico Modules Lua API

`mosaico_modules` exposes Mosaico expansion-slot discovery, exclusive slot claim/release, and slot GPIO/I2C mapping to Lua. It shares ownership with native Mosaico drivers (for example `camera_service`) through `mosaico_module_mgr`, so Lua scripts and native drivers arbitrate slots cleanly without interfering with background EEPROM scanning.

## API

### `mosaico_modules.list()`

Returns an array containing the current `left` and `right` slot snapshots.

### `mosaico_modules.get(slot)`

Returns one slot snapshot. `slot` must be `"left"` or `"right"`.

### `mosaico_modules.rescan([slot])`

Requests an asynchronous scan and returns `true`. Omit `slot`, or pass `"all"`, to scan both slots.

### `mosaico_modules.map_gpio(slot, left_gpio)`

Maps a canonical left-slot GPIO onto `"left"` or `"right"` (including the H1..H15 mirror pairs such as `53 <-> 46` and `33 <-> 59`).

### `mosaico_modules.claim([slot, ]options)`

Atomically claims a matching free expansion slot and returns a `<close>`-capable lease object (or `nil, {code, message}`).
On v1.0 mainboards, `claim()` also enables the shared `codec_3v3` (`GPIO56`) expansion power rail (a no-op on v1.2).

- Positional `slot`: optional `"left"`, `"right"`, or `"auto"` (default `"auto"`).
- `options.slot`: alternative to the positional `slot` when omitting the first string argument.
- `options.type`: required board type name (`"relay"`, `"matrix_led"`, `"tof"`, `"thermal"`, `"handle"`, `"interaction"`, `"key_array"`, `"rotary_knob"`, `"lighting_ctrl"`, `"side_power"`, `"touch_exp"`, `"motion_ctrl"`, `"ir_env"`, `"drive_gen"`, `"dual_nfc"`, etc.) or numeric `0..255` type ID (optional only when `allow_invalid_descriptor = true`).
- `options.board_id`: optional `0..65535` subtype ID (for example `1` vs `2` on `"lighting_ctrl"`). When specified (including `0`), it matches strictly; omit to match any `board_id`.
- `options.timeout_ms`: optional wait timeout `0..60000` (default `0`). Supports Lua job cancellation while waiting.
- `options.allow_invalid_descriptor`: optional boolean; requires an explicit `"left"` or `"right"` slot and cannot be combined with `board_id`. When `type` is omitted, it matches only invalid descriptors (not valid ones).
- `options.use_slot_control_gpio`: optional boolean; suspends discovery while reusing the slot address-select GPIO (`GPIO14` / `GPIO39`) and restores it on release.
- `options.probe_while_claimed`: optional boolean; keeps probing fixed-address EEPROMs while `use_slot_control_gpio = true`.

Lease methods:
- `lease:info()` returns the live slot snapshot (including `i2c_port` and mapped `pins`).
- `lease:map_gpio(left_gpio)` maps a canonical left-slot GPIO onto the claimed slot.
- `lease:release()` / `lease:close()` releases the slot explicitly and is idempotent. Unreleased leases are automatically released when the Lua VM shuts down or on GC.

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
    board_variant = "v1.2",      -- "v1.0" or "v1.2"
    i2c_port = 1,                -- 0 on v1.0, 1 on v1.1/v1.2
    i2c_sda = 0,
    i2c_scl = 1,
    address_select_gpio = 14,
    rotated_180 = false,
    pins = { h1 = 55, h2 = 53, h3 = 19, h4 = 48, h5 = 18, h6 = 13, h7 = 17, h8 = 12, h9 = 16, h10 = 14, h11 = 15, h12 = 4, h13 = 33, h15 = 34 },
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

Operational failures return `nil, {code, message}` (`code` may be `"not_found"`, `"timeout"`, `"cancelled"`, `"unavailable"`, `"no_memory"`, `"not_supported"`, `"busy"`, `"closed"`, or `"hardware_error"`). Invalid arguments raise a Lua argument error. A watcher timeout is a
normal `nil, {code = "timeout", message = ...}` result.

## Example

```lua
local modules = require("mosaico_modules")
local i2c = require("i2c")

local slots, err = modules.list()
assert(slots, err and err.message)
for _, slot in ipairs(slots) do
    print(slot.slot, slot.presence, slot.i2c_port, slot.descriptor and slot.descriptor.type)
end

local lease <close>, claim_err = modules.claim({ type = "ir_env", timeout_ms = 1000 })
if lease then
    local info = assert(lease:info())
    local bus <close> = i2c.borrow(info.i2c_port)
    print("AHT30 present:", bus:probe(0x38), "LDR pin:", info.pins.h2)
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
