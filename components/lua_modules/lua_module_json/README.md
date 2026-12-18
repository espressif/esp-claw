# Lua JSON Module

This module provides JSON encode and decode helpers for Lua scripts.

## API

| Function | Purpose |
| --- | --- |
| `json.encode(value)` | Serialize a Lua value to a compact JSON string. |
| `json.decode(text)` | Parse a JSON string into a Lua value (`json.null` for null). |
| `json.array(table)` | Tag a table to encode as a JSON array (including `{}`). |
| `json.object(table)` | Tag a table to encode as a JSON object. |
| `json.null` | Sentinel representing JSON `null` inside Lua tables. |

## Example

```lua
local json = require("json")

local text = json.encode({
    ok = true,
    value = 3,
    list = {1, 2, "x"},
})

local data = json.decode(text)
print(data.ok, data.list[3])
```

## Details

### `json.encode(value) -> string`

Serializes a Lua value to a compact JSON string.

Supported values:

- `nil` -> `null`
- boolean -> JSON boolean
- number -> JSON number
- string -> JSON string
- table -> JSON array or object

Tables with consecutive positive integer keys starting at `1` encode as arrays. String-keyed tables encode as objects; an untagged empty table is an object. Mixed and sparse tables are rejected. Use `json.array({})` for an empty array and `json.object({})` for an explicit object. Decoding preserves these container tags.

`json.null` represents JSON null without deleting a table field or creating an array hole. Both `nil` and `json.null` encode as null. Text must be UTF-8; embedded NUL is escaped on encoding and restored on decoding, including object keys. Use files for binary data.

Integer IDs outside the safe JSON integer range must be strings. Decoding uses Lua integers when possible, including on firmware built with 32-bit Lua. An integer that no Lua number can hold exactly, such as a millisecond timestamp on 32-bit Lua or any integer beyond the safe JSON range, decodes as a string with its original digits. Fractional numbers follow the configured Lua floating-point precision. Non-finite numbers are rejected. Encoding and decoding have a 256 KiB budget and a nesting limit of 64.

Unsupported Lua values, unsupported table keys, values nested too deeply, and allocation failures raise a Lua error.

### `json.decode(text) -> value`

Parses a JSON string and returns the corresponding Lua value.

Mappings:

- JSON object -> Lua table
- JSON array -> 1-based Lua array table
- JSON string -> Lua string
- JSON number -> Lua number, or the original digits as a string for an integer that Lua cannot represent exactly
- JSON boolean -> Lua boolean
- JSON `null` -> `json.null`

Invalid JSON, duplicate object keys, trailing data, invalid UTF-8 and values exceeding the limits raise a Lua error.

### `json.array(table)` / `json.object(table)`

Tag and return the given table. Array contents must be consecutive integer keys; object contents must have string keys. Tags do not permit mixed or sparse tables.
