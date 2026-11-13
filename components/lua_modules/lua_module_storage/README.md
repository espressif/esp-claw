# Lua Storage

Filesystem access through `local storage = require("storage")`.

## API

| Function | Behavior / return value |
| --- | --- |
| `get_root_dir()` | Return the writable DATA root path. |
| `join_path(...)` | Join path strings, ignoring empty components and duplicate separators between components. Does not resolve `..` or create directories. |
| `exists(path)` | Return whether the path exists. |
| `stat(path)` | Return `{ type, size, mtime, mode }`, or `nil, detail` on failure. |
| `mkdir(path)` | Create a directory; return `true` on success. |
| `write_file(path, content, mode)` | Write binary contents; mode is `"write"` (default), `"append"`, or exclusive `"create"`; return `true` on success. |
| `read_file(path, opts)` | Read a binary string, at most 256 KiB. Optional `{offset=0, max_bytes=...}` reads a bounded chunk. Without opts, oversized files raise an error. |
| `copy_file(source, destination, opts)` | Stream a file in 4 KiB chunks; default exclusive destination, optional `{overwrite=true, max_bytes=...}`. Failure removes the incomplete destination. |
| `listdir(path)` | Return entries with `name`, `type`, and, when available, `size`, `mtime`, and `mode`. |
| `remove(path)` | Delete a file or empty directory; return `true` on success. |
| `remove_tree(path)` | Recursively delete a DATA child path; return `true` if deleted or already missing, or `nil, detail` on failure. |
| `rename(old_path, new_path)` | Rename or move a path; return `true` on success. |
| `get_free_space()` | Return `{ total, free, used }` in bytes for DATA storage. |

## Removal and errors

- `remove()` raises a Lua error on failure, including missing paths and non-empty directories. Use `pcall(storage.remove, path)` to handle it.
- `remove_tree()` accepts only absolute descendants of DATA. The DATA root itself, `.`/`..`, repeated separators, and trailing separators are rejected. Paths must be shorter than 1024 bytes; directory depth is limited to 16 levels, including the target directory.
- Recursive deletion may be partial on failure. Do not modify the target tree concurrently.
- `detail` returned by `stat()` and `remove_tree()` contains `code`, `errno`, `operation`, `path`, and `message`. Invalid arguments may raise Lua errors instead.

## Example

```lua
local storage = require("storage")

local dir = storage.join_path(storage.get_root_dir(), "demo")
local file = storage.join_path(dir, "test.txt")

storage.mkdir(dir)
storage.write_file(file, "hello")
print(storage.read_file(file))
storage.remove(file)
storage.remove(dir)
```

## Limits and ownership

File paths must be canonical absolute paths inside SYSTEM or DATA. FAT short-name aliases
(`~`), trailing dots/spaces and ambiguous separators are rejected. Only DATA is writable.
Runtime-owned result files are read-only and visible only to the owning principal/session
(or privileged router/service/console jobs). Recursive mutations cannot delete or move their
parent directory. This policy does not isolate arbitrary DATA files between Apps.

List operations reject directories over 1024 visible entries instead of truncating. Byte counts
that exceed Lua's integer range are decimal strings to avoid precision loss. Storage operations
block the current job; file copies check cancellation between chunks. Buffers share the job
allocation budget and files/directories close even if Lua allocation fails. Writes and copies
are not transactions: an explicit overwrite can destroy the old content on failure. Use an
exclusive temporary destination followed by rename when replacement is required. Do not
modify the same path concurrently.

Existing storage operations generally raise Lua errors on I/O failure; `stat` and `remove_tree`
return `nil, detail`. `get_app_setting(key, default)` and `set_app_setting(key, value)` store
small App strings in NVS (`key`: 1..15 bytes; value: less than 4096 bytes, without NUL).
