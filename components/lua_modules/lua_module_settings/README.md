# Lua Settings

Unified read/write access to non-secret persistent device settings through `local settings = require("settings")`.

## API

| Function | Purpose |
| --- | --- |
| `settings.schema([key])` | Return metadata (`type`, `default`, plus `min`/`max` for integers or `max_len` and optional `options` for strings) for all available public settings, or for one `key`. |
| `settings.get([key])` | Return a table of all public settings, or the typed value of `key`. |
| `settings.set(key, value)` | Validate, persist, and apply one public setting. |
| `settings.set(table)` | Validate, persist, and apply a batch of public settings. |

## Conventions

- Only public non-secret fields supported on the current device are exposed; secret credentials are never exposed.
- Values are converted automatically to Lua `integer`, `boolean`, or `string` according to the field schema.
- Unknown or non-public keys return `nil, {code = "not_found", message}` on `get(key)`, `schema(key)`, and `set(...)`.
- Invalid argument types, out-of-range integers, or disallowed option values raise Lua errors on `set`.
- Operational failures return `nil, {code, message}` with codes `not_found`, `invalid_arg`, `busy`, `timeout`, `unsupported`, or `failed`.

## Example

```lua
local settings = require("settings")

local schema = settings.schema()
local all = assert(settings.get())
print(all.display_brightness, all.audio_output_volume, all.ui_language)

assert(settings.set("display_brightness", 75))
assert(settings.set({ audio_output_volume = 60, audio_input_gain = 24 }))
```
