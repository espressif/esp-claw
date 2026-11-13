# Thread Lua module

`thread` starts and manages Lua jobs and provides named queues, semaphores,
and locks shared between independent async jobs.

## API

### `thread`

- `thread.run(path, args, opts)` executes a child VM on the current task and returns its Lua value, or `nil, {code, message}` on failure. Pack multiple return values into one table. A child returning no value produces `json.null`.
- `thread.start(path, args, opts)` returns `{job_id, status="accepted"}` after submitting an asynchronous child, or `nil, {code, message}`. Acceptance does not mean completion.
- `thread.list(status)` returns job metadata as an array. Omit `status` for all visible jobs, or filter by `queued`, `running`, `stopping`, `done`, `failed`, `timeout`, `stopped`.
- `thread.get(job_id_or_name)` returns a snapshot with `status` and, when complete, `value`, `error`, or `result_ref`. A result reference contains a JSON file path and its runtime-scoped expiration; copy it to user storage to retain it.
- `thread.tail(job_id_or_name, since_seq, max_bytes)` returns logs separately from values. Sequence offsets are decimal strings. Check `log_encoding` (`utf-8` or `base64`) and `log_truncated`.
- `thread.stop(job_id_or_name)` requests cooperative cancellation and returns a snapshot. `stopping` means cleanup is still pending.

All job operations return `nil, {code, message}` when rejected. Jobs and named synchronization objects are scoped to the caller's principal and session. Model-originated code cannot change that identity.

Paths are absolute and under the configured SYSTEM/DATA roots. `args` is a table encoded as a JSON object and becomes the child's global `args`. `opts.timeout_ms` defaults to the runtime deadline; explicit `0` adds no deadline, but cannot extend the parent's deadline. Async options also accept `name`, `exclusive`, and `replace`. Replacement cancels the conflicting job and returns `busy` until cleanup finishes; retry submission only after checking the old job.

Children share the parent's Lua allocation budget. Parent cancellation propagates to descendants; cancelling one child leaves its parent and siblings running. Synchronous children do not acquire another worker slot. Asynchronous submissions return `busy` when ordinary worker capacity is full. Runtime limits are configured under **Lua runtime budgets** in Kconfig.

### `thread.sync`

- `thread.sync.queue_create(name, opts)` creates a queue. `opts.depth` defaults
  to `8` and is limited to `1..32`; `opts.item_size` defaults to `256` and is
  limited to `1..4096`.
- `thread.sync.queue_send(name, value, timeout_ms)` sends a Lua string as raw
  bytes. The string may contain `\0` bytes and must be no larger than the
  queue's `item_size`.
- `thread.sync.queue_recv(name, timeout_ms)` returns the received raw byte
  string. It returns `nil, "timeout"` on timeout and `nil, "stopped"` when the
  Lua job is stopped.
- `thread.sync.queue_delete(name)` deletes an idle empty queue. Queues with
  waiters or pending messages return `nil, "busy"`.
- `thread.sync.sem_create(name, opts)` creates a counting semaphore.
  `opts.max` is `1..255` and `opts.initial` is `0..max`.
- `thread.sync.sem_give(name)` gives a semaphore.
- `thread.sync.sem_take(name, timeout_ms)` returns `true` on success,
  `false, "timeout"` on timeout, and `false, "stopped"` when the Lua job is
  stopped.
- `thread.sync.sem_delete(name)` deletes an idle semaphore.
- `thread.sync.lock_create(name)` creates a mutex lock.
- `thread.sync.lock(name, timeout_ms)` returns `true` on success,
  `false, "timeout"` on timeout, and `false, "stopped"` when the Lua job is
  stopped.
- `thread.sync.unlock(name)` unlocks a mutex. Only the Lua job that
  acquired it can unlock it.
- `thread.sync.lock_delete(name)` deletes an idle unlocked mutex.

Timeouts default to `0`, which means non-blocking. Permanent blocking is not
supported.

## Example

```lua
local thread = require("thread")
local storage = require("storage")

local script_path = storage.join_path(storage.get_root_dir(), "scripts", "worker.lua")
local value, err = thread.run(script_path, {
    mode = "sync",
}, {
    timeout_ms = 5000,
})
assert(value, err and err.message)
print(require("json").encode(value))

thread.sync.queue_create("ui_cmd", { depth = 8, item_size = 2048 })
thread.sync.queue_send("ui_cmd", "set_text\0hello", 1000)
local msg, err = thread.sync.queue_recv("ui_cmd", 500)
thread.sync.queue_delete("ui_cmd")
```
