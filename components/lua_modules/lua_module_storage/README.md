# Lua Storage

Directory, metadata and free-space helpers through `local storage = require("storage")`.
Read, write, remove and rename files with the standard `io.open`, `os.remove` and
`os.rename`; both libraries apply the same runtime path policy.

## API

| Function | Behavior / return value |
| --- | --- |
| `get_root_dir()` | Return the writable DATA root path. |
| `join_path(...)` | Join path strings, ignoring empty components and duplicate separators between components. Does not resolve `..` or create directories. |
| `exists(path)` | Return whether the path exists. |
| `stat(path)` | Return `{ type, size, mtime, mode }`, or `nil, detail` on failure; `type` is `"file"`, `"dir"` or `"other"`. |
| `mkdir(path)` | Create a directory and any missing parents, like `mkdir -p`; return `true` on success or when it already exists as a directory, or `nil, detail` on failure. |
| `listdir(path)` | Return entries with `name` and, when the entry can be stat'ed, the `stat` fields `type`, `size`, `mtime`, and `mode`, or `nil, detail` on failure. |
| `remove_tree(path)` | Recursively delete a DATA child path; return `true` if deleted or already missing, or `nil, detail` on failure. |
| `get_free_space()` | Return `{ total, free, used }` in bytes for DATA storage. |
| `format_data()` | Schedule erasing all DATA storage and restart the device to apply it; return `true`, or `nil, {code, message}`. Present only when the application supports formatting. |

## Example

```lua
local storage = require("storage")

local dir = storage.join_path(storage.get_root_dir(), "demo")
local path = storage.join_path(dir, "test.txt")

storage.mkdir(dir)
do
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write("hello") and file:close())
end
do
    local file <close> = assert(io.open(path, "rb"))
    print(file:read("a"))
end
assert(storage.remove_tree(dir))
```

## Limits and errors

- Paths must be canonical absolute paths inside SYSTEM or DATA. FAT short-name aliases (`~`), trailing dots/spaces and ambiguous separators are rejected; only DATA is writable. Runtime-owned result files are read-only and visible only to their owner. This policy does not isolate DATA files between Apps.
- `mkdir()` and `listdir()` return `nil, detail` on filesystem or budget failure; the `mkdir()` message names the failing level and its `strerror` text, and an existing non-directory fails with `ENOTDIR` (`Not a directory`). `listdir()` fails with `entry_limit` beyond 1024 visible entries instead of truncating.
- `remove_tree()` accepts only absolute descendants of DATA. The DATA root itself, `.`/`..`, repeated separators, and trailing separators are rejected. Paths must be shorter than 1024 bytes; directory depth is limited to 16 levels, including the target directory. Deletion may be partial on failure; do not modify the target tree concurrently.
- `detail` returned by `stat()`, `mkdir()`, `listdir()` and `remove_tree()` contains `code` and `message`; filesystem errors also include `errno`, `operation` and `path`. Invalid arguments raise Lua errors instead.
- Byte counts that exceed Lua's integer range are decimal strings to avoid precision loss.
- `format_data()` **erases every DATA file; settings in NVS (Wi-Fi, LLM, IM credentials) are kept**. When the Agent calls `format_data()` through `lua_exec`, the user must confirm that the device will erase DATA and restart. Background Agent jobs cannot format DATA. The restart it schedules cannot be cancelled. On the next boot the active DATA storage (SD card or flash `storage` partition) is formatted before any service opens it, then the defaults in `/system/.recovery` are restored. Errors: `busy` while a restart is pending (nothing is recorded), `format_failed` when the request could not be stored. Raises the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) if the job is cancelled or its deadline passes before the format request is scheduled.
- FAT `os.rename` does not replace an existing destination. To replace a file, write a temporary file, remove the old one, then rename.
- On FATFS, file size in the directory entry is only guaranteed to update after `file:close()`. In background loops or periodic writers, open, write, and close per update (using `local f <close> = ...`) instead of holding a handle open with only `file:flush()`.
