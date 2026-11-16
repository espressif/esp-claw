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
| `read_lines(path, opts)` | Read numbered UTF-8 fragments with a SHA256 version and continuation cursor; see below. |
| `edit_file(path, opts)` | Validate literal edits against `expected_version`, preview or recoverably replace one DATA file. |
| `grep_files(root, opts)` | Search UTF-8 files with literal queries, basename globs, context and bounded continuation. |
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

## Text development APIs

All three APIs use the existing runtime path policy and job allocation budget. Their operational
failures return `nil, {code, message}`; invalid arguments raise Lua errors. Text must be valid
UTF-8 without NUL; files are limited to 8 MiB. Positions are one-based Unicode scalar columns
and logical line numbers, not display-cell columns. CRLF and LF terminate lines; no phantom
empty line is added after a final newline. `read_file` remains the binary byte-range API.

### Numbered reads

```lua
local page, err = storage.read_lines(path, {
    start_line = 120, max_lines = 80, max_bytes = 8192,
})
assert(page, err and err.message)
-- page = {version, lines={{line, column, text, continued}, ...}, eof, next_cursor?}
local next_page = page.next_cursor and storage.read_lines(path, {cursor=page.next_cursor})
```

`start_line` defaults to 1 and cannot be combined with `cursor`. `max_lines` defaults to 80
(1..1024 fragments); `max_bytes` defaults to 8192 (1024..32768 serialized JSON bytes, including
metadata). A long logical line is split into UTF-8-safe fragments of at most 1024 bytes;
`continued=true` means that line continues in the next fragment. Smaller result budgets use
smaller fragments. Line and column identify each fragment's start. CRLF bytes are omitted
from `text`; edits preserve all bytes outside their literal matches.

The version is a 64-character SHA256 of the complete original bytes. Each page hashes the file
again with bounded memory, so continuation has O(file size) validation I/O. A changed file
returns `version_conflict`. Treat cursor tables as opaque: they can be JSON round-tripped,
but their representation is not a stable API and they never grant path access. End of file
sets `eof=true` and omits `next_cursor`; a start line past EOF returns an empty page.

### Versioned literal edits

```lua
local page = assert(storage.read_lines(path))
local edit = {
    expected_version=page.version,
    edits={{old_text='timeout=100', new_text='timeout=200', expected_matches=1}},
    dry_run=true,
}
local preview = assert(storage.edit_file(path, edit))
edit.dry_run = false
local receipt = assert(storage.edit_file(path, edit))
-- {applied, dry_run, previous_version, version, bytes_before, bytes_after,
--  matches={1}, cleanup_pending=false}
```

Supply 1..16 edits. `old_text` is nonempty and at most 512 bytes; `new_text` is at most
2048 bytes; combined old/new fragments are at most 8192 bytes. `expected_matches` defaults
to exactly 1 and must be positive. All edits match the same original bytes simultaneously.
Missing/extra matches return `match_count`; overlapping occurrences (including self-overlap)
return `overlapping_edits`. Validation errors leave the original intact. Replacements never
become input to another edit. `dry_run` performs validation and returns counts, sizes and the
prospective version without creating replacement files. It is a preview receipt, not a diff.

The device still streams a full replacement file: temporary work does not grow with file size.
It exclusively creates `<path>.claw-edit.new`, flushes/fsyncs it, revalidates the preimage,
then flushes/fsyncs `<path>.claw-edit.txn` before renaming the original to
`<path>.claw-edit.bak` and installing the replacement. Enough free space for both full files
and the small journal is required. These suffixes are reserved, hidden from listing/search,
and protected against ordinary storage operations and recursive deletion.

Before accessing a target, cooperating storage calls recover its sidecars. Recovery verifies
recorded hashes, completes a prepared replacement or restores a valid backup. Ambiguous
states return `recovery_conflict` and preserve evidence. Commit failures retain recovery files;
`recovery_required` means rollback also failed. A successful receipt with `cleanup_pending=true`
means the new file is installed but sidecar cleanup must be retried through a subsequent access.
Recovery also works after runtime restart. FAT replacement is recoverable, not a guarantee of
POSIX atomic visibility or power-loss durability from the underlying media/controller.

### Bounded literal search

```lua
local opts = {query='timeout', include={'*.lua','*.md'}, recursive=true,
              context_lines=2, max_matches=50, max_bytes=8192}
repeat
    local page = assert(storage.grep_files(storage.get_root_dir(), opts))
    -- page.matches: {path, version, line, column, snippet, truncated,
    --                before={{line,text,truncated}}, after={...}, context_truncated}
    opts.cursor = page.next_cursor
    if page.complete then break end
    -- Inspect page.reason; raise the corresponding budget if no progress is possible.
until false
```

Search is case-sensitive literal UTF-8, with a query of 1..256 bytes without CR/LF/NUL.
It returns the first occurrence per logical line, including matches crossing 4 KiB I/O chunks
and long-line fragments. `include` accepts up to 16 basename globs (`*`, `?`, at most 128 bytes
each); omitted/empty includes all names. `recursive` defaults true; `include_hidden` defaults
false. Binary/invalid UTF-8 files are classified before matching and counted in `skipped_binary`.
Context defaults to 2 lines (0..4); snippets are at most 256 UTF-8 bytes from each line's start.
`truncated` flags long snippets; `context_truncated` flags bounded context scanning. The match's
column may lie beyond the snippet. Context can be incomplete even when traversal completes.

Budgets per call: `max_matches=50` (1..1024), `max_bytes=8192` (1024..32768 serialized bytes),
`max_files=128` (1..1024), `max_entries=4096` (1..65536), `max_depth=16` (0..16),
`max_scan_bytes=1048576` (8192..16777216), and `max_ms=1000` (1..5000). Scanned bytes include
hash validation, matching, overlap restoration and context reads. At least a full-file hash
plus 8 KiB of scan allowance must fit before opening a file; `required_scan_bytes` reports this
minimum at `scan_limit`. The work buffer is 8 KiB; directory and cursor metadata are also
bounded and call-scoped. Result size or the job memory budget can impose an earlier limit.

`complete=false` always carries `reason` and `next_cursor` (unless even metadata cannot fit,
which returns `nil, detail`). Reasons include `match_limit`, `result_limit`, `scan_limit`,
`file_limit`, `entry_limit`, `depth_limit`, `time_limit`, `cancelled`, or explicit I/O/version
errors. A reserved edit sidecar stops traversal with `recovery_required` and `blocked_path`,
so an interrupted replacement cannot silently disappear from search. Access that target
(e.g. `read_lines(blocked_path)`) to recover it, then restart the search after recovery.
Resume with the same root/query/include/context/recursive/hidden settings; budgets may
change. An over-8-MiB file produces `file_too_large`, not a successful empty search. Resume
reopens directory streams in native order; use an unchanged tree. Storage mutations in the
same runtime invalidate search cursors (`stale_cursor`), and the current file's version is
checked on continuation. A restart also invalidates search cursors. Native VFS/HTTP/Lua io
writers outside this module are not locked or covered by a whole-tree snapshot; callers must
coordinate them, especially directory changes between pages.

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
modify the same path concurrently through external writers.

Filesystem operations in the same registered storage instance share a cancellable mutex.
Only the small mutex/generation context persists; text I/O work, traversal state, edit plans,
hashes and handles are allocated on each call and released on return or Lua errors. No new
tasks are created. Results and caller-owned Lua strings still consume the job budget.
`edit_file` supplies the recovery protocol described above; ordinary `write_file` and
`copy_file` retain their existing nontransactional behavior.

Existing storage operations generally raise Lua errors on I/O failure; `stat` and `remove_tree`
return `nil, detail`. `get_app_setting(key, default)` and `set_app_setting(key, value)` store
small App strings in NVS (`key`: 1..15 bytes; value: less than 4096 bytes, without NUL).

## Tests

`test/storage_text.lua` exercises the public text APIs in a runtime with `storage` and `json`.
From the repository root, run
`python3 components/runtime/claw_lua_runtime/test_host/run_tests.py --suite storage` for both
Lua numeric ABIs under ASan/UBSan. Host fixtures use Python SHA256 as an independent oracle,
large files, injected fsync/rename failures and recovery in a fresh runtime. Host hashing
uses OpenSSL (`libssl-dev`); firmware hashing uses ESP-IDF's PSA SHA256 backend.
