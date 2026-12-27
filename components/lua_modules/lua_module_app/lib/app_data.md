# App data

`app_data` saves Lua tables as plain JSON for a running App. It requires `app`, `storage` and `json`.

## API

| Call | Result |
| --- | --- |
| `app_data.load(name?)` | Return the saved table, or `{}` if no file or recovery copy exists. |
| `app_data.save(data, name?)` | Write the table and return `true`. Requires a successful load of that file in this Lua job. |
| `app_data.dir()` | Return `<DATA>/app_data/<app_id>` without creating it. |

The default file is `data.json`. For a separate file, pass the same name to both calls, without `.json`. Invalid names raise; use 1–63 ASCII letters, digits, `_` or `-`. Each file holds up to 32 KiB of JSON.

## Example

Update the loaded table to preserve fields you don't recognize.

```lua
local app_data = require("app_data")
local data, err = app_data.load()
if not data then return nil, err end
data.visits = (tonumber(data.visits) or 0) + 1
return app_data.save(data)
```

## Errors and recovery

Calls are synchronous. The App and its workers share a directory, so use one writer per file. DATA is not an access-control boundary.

Failures return `nil, {code, message}`. A failed load blocks writes to that file until a successful reload. If saving fails, keep the pending changes for retry.

- `not_app`: the job has no App identity. `not_loaded`: load the file first.
- `invalid_data`, `too_large`: check JSON compatibility and size.
- `corrupt`, `decode_failed`, `io_error` or a `storage` error: report the error instead of overwriting with defaults.

`load` falls back to `.bak` if the main file is missing or malformed. It tries `.tmp` only when both are missing.

`save` creates the directory on demand and writes a temporary file before replacing the main file. It keeps the previous file as `.bak` or, if damaged, `.corrupt`. Move an existing `.corrupt` aside before preserving another. If replacement fails, `save` attempts rollback. Recovery is not a power-loss guarantee.
