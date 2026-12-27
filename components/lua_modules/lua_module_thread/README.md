# Thread Lua module

`thread` starts and manages Lua jobs and provides named queues, semaphores,
and locks shared between independent async jobs.

## API

| Function | Purpose |
| --- | --- |
| `thread.run(path, args, opts)` | Run a child VM synchronously and return its value or `nil, {code, message}`. |
| `thread.start(path, args, opts)` | Submit an async child job and return `{job_id, status="accepted", watch?}`. |
| `thread.list(status?)` | List visible jobs, optionally filtered by status. |
| `thread.get(job_id_or_name)` | Return job snapshot with `status` and terminal `value`, `error`, or `result_ref`. |
| `thread.tail(job_id_or_name, since_seq, max_bytes)` | Return job log chunk with `log_encoding` and `log_truncated`. |
| `thread.stop(job_id_or_name)` | Request cooperative cancellation and return a snapshot. |
| `thread.ipc.open(job_id)`, `thread.ipc.self()` | Open a job mailbox sender or get the current VM endpoint (`send`, `recv`, `recv_into`). |
| `thread.ipc.buffer(cap)`, `thread.ipc.bytes(buf, n)` | Allocate a transfer buffer or copy `n` bytes to a Lua string. |
| `thread.ipc.wait(sources, timeout_ms?)`, `thread.ipc.deadline(ms)` | Wait for ready sources (`inbox`, `lvgl`, `stream`, `driver`, `cancel`, watches). |
| `thread.ipc.report_progress(val)`, `thread.ipc.request_cancel(id)`, `thread.ipc.cancel_requested()` | Publish JSON progress or signal/poll cooperative cancellation. |
| `thread.ipc.stream_writer(job_id)` | Acquire a single-writer byte stream (`write`, `close`, `stats`). |
| `thread.sync.queue_create(name, opts)`, `queue_send`, `queue_recv`, `queue_delete` | Create, send to, receive from, or delete a named byte queue. |
| `thread.sync.sem_create(name, opts)`, `sem_give`, `sem_take`, `sem_delete` | Create, give, take, or delete a named counting semaphore. |
| `thread.sync.lock_create(name)`, `lock`, `unlock`, `lock_delete` | Create, acquire, release, or delete a named mutex lock. |

## Instance-bound IPC

`thread.start(path, args, {inbox=true, watch=true})` provisions the mailbox and observer before returning its `{job_id,status,watch}` receipt. The default is eight 256-byte slots. Use `inbox={depth=4,item_size=512}` to change it. The maxima are 32 slots and 4096 bytes per slot. Admission charges the slots to the job family's shared allocation budget.

```lua
local thread = require("thread")
local ipc = thread.ipc
local job = assert(thread.start(worker_path, {}, {inbox=true, watch=true}))
local send = assert(ipc.open(job.job_id))
assert(send:send("start"))
while true do
    local ready = assert(ipc.wait({"lvgl", job.watch}))
    if ready.lvgl then require("lvgl").process_events(0, 8) end
    if ready[job.watch] == "terminal" then return assert(job.watch:result()) end
    if ready[job.watch] == "progress" then
        local value, sequence = job.watch:progress()
        print(sequence, value)
    end
end
```

- A sender opens a specific job ID within the same trusted source, principal, session and App instance. `send:send(bytes)` and `send:send(buffer, length)` try one FIFO enqueue. Rejection returns `nil, {code,message}` with codes including `full`, `too_large` and `closed`. A restarted job gets a fresh endpoint.
- The receiving VM uses `ipc.self():recv()` for a binary string or `recv_into(ipc.buffer(capacity))` for a byte count. An undersized destination leaves the message queued. `ipc.bytes(buffer,n)` explicitly copies bytes into a Lua string.
- `ipc.wait(sources[, timeout_ms])` returns all ready sources in a table. Strings include `inbox`, `lvgl`, `stream`, `driver` and `cancel`. A watch is a key whose value is `progress`, `terminal` or `closed`. An empty table indicates the per-call timeout or `ipc.deadline` expiry. Zero probes immediately. An `ipc.deadline(ms)` can be reused across waits. Omitting the timeout waits for a source or the job deadline.
- `ipc.report_progress(value)` replaces the latest JSON value (up to 1024 encoded bytes). `watch:progress()` returns that value and its sequence. `watch:result()` consumes the pinned terminal snapshot. `watch:close()` or VM cleanup releases the pin. Terminal readiness takes precedence over unread progress.
- `ipc.request_cancel(job_id)` wakes the recipient even with a full inbox. The recipient checks `ready.cancel` or `ipc.cancel_requested()` at a business-safe point. `thread.stop` requests runtime cancellation, which makes `ipc.wait()` raise the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination), as does the job deadline.
- `stream_bytes=N` provisions a single-writer byte ring up to 64 KiB. Acquire `ipc.stream_writer(job_id)`, call `writer:write(bytes)` and use the returned accepted byte count. The receiver drains with `rx:read_into(buffer[,n])`. Overflow discards incoming bytes and increments `rx:stats().dropped_bytes`. Close the writer before attaching another. Stats also expose available bytes, capacity, queued messages, peak depth and successful endpoint backing allocations.

Progress sequences and dropped-byte counters use Lua integers. Counts above the build's maximum Lua integer are returned as exact decimal strings.

## Details

### `thread`

- `thread.run(path, args, opts)` executes a child VM on the current task and returns its Lua value, or `nil, {code, message}` on failure. Pack multiple return values into one table. A child returning no value produces `json.null`.
- `thread.start(path, args, opts)` returns `{job_id, status="accepted"}` after submitting an asynchronous child, or `nil, {code, message}`. Acceptance does not mean completion.
- `thread.list(status)` returns job metadata as an array. Omit `status` for all visible jobs, or filter by `queued`, `running`, `stopping`, `done`, `failed`, `timeout`, `stopped`.
- `thread.get(job_id_or_name)` returns a snapshot with `status` and, when complete, `value`, `error`, or `result_ref`. A result reference contains a JSON file path and its runtime-scoped expiration; copy it to user storage to retain it.
- `thread.tail(job_id_or_name, since_seq, max_bytes)` returns logs separately from values. Sequence offsets are decimal strings. Check `log_encoding` (`utf-8` or `base64`) and `log_truncated`.
- `thread.stop(job_id_or_name)` requests cooperative cancellation and returns a snapshot. `stopping` means cleanup is still pending.

A string of 16 hexadecimal digits always denotes an ID. For a job named that way, use its actual ID from `thread.start`. Other strings select the newest visible job with that name. Stopping a job keeps the original ID even if its name is reused.

All job operations return `nil, {code, message}` when rejected. Jobs and named synchronization objects are scoped to the caller's principal and session. Model-originated code cannot change that identity.

Paths are absolute and under the configured SYSTEM/DATA roots. `args` is a table encoded as a JSON object and becomes the child's global `args`. `opts.timeout_ms` defaults to the runtime deadline; explicit `0` adds no deadline, but cannot extend the parent's deadline. Async options also accept `name`, `exclusive`, and `replace`. Replacement cancels the conflicting job and returns `busy` until cleanup finishes; retry submission only after checking the old job.

Children share the parent's Lua allocation budget. Parent cancellation propagates to descendants; cancelling one child leaves its parent and siblings running. Synchronous children do not acquire another worker slot. Asynchronous submissions return `busy` when ordinary worker capacity is full.

### `thread.sync`

Queue, semaphore and lock waits raise the same job termination error on job cancellation or deadline expiry. Per-call timeouts keep the results below.

- `thread.sync.queue_create(name, opts)` creates a queue. `opts.depth` defaults
  to `8` and is limited to `1..32`; `opts.item_size` defaults to `256` and is
  limited to `1..4096`.
- `thread.sync.queue_send(name, value, timeout_ms)` sends a Lua string as raw
  bytes. The string may contain `\0` bytes and must be no larger than the
  queue's `item_size`.
- `thread.sync.queue_recv(name, timeout_ms)` returns the received raw byte
  string, or `nil, "timeout"` on a per-call timeout.
- `thread.sync.queue_delete(name)` deletes an idle empty queue. Queues with
  waiters or pending messages return `nil, "busy"`.
- `thread.sync.sem_create(name, opts)` creates a counting semaphore.
  `opts.max` is `1..255` and `opts.initial` is `0..max`.
- `thread.sync.sem_give(name)` gives a semaphore.
- `thread.sync.sem_take(name, timeout_ms)` returns `true` on success,
  or `false, "timeout"` on a per-call timeout.
- `thread.sync.sem_delete(name)` deletes an idle semaphore.
- `thread.sync.lock_create(name)` creates a mutex lock.
- `thread.sync.lock(name, timeout_ms)` returns `true` on success,
  or `false, "timeout"` on a per-call timeout.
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
