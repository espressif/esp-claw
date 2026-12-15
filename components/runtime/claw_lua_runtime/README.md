# Lua runtime

This component owns Lua execution and value conversion without depending on
capability registration, Agent, Router, or business modules.

Create an instance with claw_lua_runtime_create, register module open functions,
cleanup callbacks and package directories, then start it. Configuration strings
are copied. Module contexts with a destructor transfer ownership on successful
registration; contexts without one and the hardware registry remain borrowed
and must outlive all VMs. Registrations freeze at first start.
The stop operation stops admission, requests cancellation and waits for cleanup.
A timeout leaves the instance intact; delete rejects active jobs.

## Jobs and identity

Submit copies the code/path, arguments and trusted execution context before
returning an accepted job ID. It starts an independent VM on a bounded task
slot. Model job management is scoped by host principal and session; privileged
Router/console/service contexts are supplied by native callers, never by script
arguments. Router gets one reserved slot in addition to ordinary concurrency;
further Router jobs use available ordinary slots. Total execution remains bounded
by `max_concurrent + 1`, so unrelated router keys can run Lua concurrently without
removing the reserved slot's protection against ordinary job saturation.
Admission failure is explicit; CLAW_LUA_ERR_BUSY means no new job was accepted.

When timeout_set is false, the configured default applies. An explicitly
specified zero timeout runs until cancelled; a host deadline takes precedence.
Cancellation changes a live job to stopping. The terminal stopped state is
published only after VM cleanup. Native operations must use the propagated
deadline/cancellation helpers and finite waits.

Repeated names/exclusive groups are scoped by ownership. Replacement requests
cancel a conflicting job and return busy while it still owns resources; callers
may retry admission after observing its terminal state. They must not rerun an
already accepted script as an automatic response to a later execution failure.

The run_child operation executes a child VM on the parent task with the same
allocation budget, cancellation and remaining deadline. It does not acquire
another worker slot. The nesting depth is bounded. Asynchronous job submission
is separate from this operation.

## Script environment

Each VM opens the stock Lua 5.5 base, package, coroutine, table, io, os,
string, math and utf8 libraries. Functions keep their standard signatures and
results; the runtime only intervenes where a function names a file, starts a
command or changes process state:

- Files are reached by absolute path under the runtime path policy: SYSTEM,
  DATA and the optional `temp_root` are readable, only DATA and `temp_root` are
  writable, and result files stay private to their session. The policy checks
  path text, which relies on these volumes having no links. A denied `io.open`, `os.remove` or `os.rename` returns
  `nil, message, errno` with `EACCES`; `io.lines`, `io.input` and `io.output`
  raise their standard "cannot open file" error.
- `CONFIG_CLAW_LUA_MAX_OPEN_FILES` limits the files all jobs hold open through
  `io`. At the limit the opening VM collects garbage once, then reports
  `EMFILE`. Close handles explicitly or with `<close>`; files still open when
  the job ends are closed by the runtime. `file:setvbuf` caps buffer sizes at
  4096 bytes and rejects negative sizes, because stdio buffers live outside
  the Lua allocation budget.
- `io.stdin` is always at end of file. `io.stdout`, `io.stderr`, `print` and
  `warn` write to the job log and, by default, the console.
- `load`, `loadfile` and `dofile` accept text chunks only. `require` uses the
  standard `package.path` searcher; `package.path` starts with the entry
  script's directory, then registered package directories, each as
  `dir/?.lua;dir/?/init.lua`. Dynamic libraries are unavailable, so
  `package.searchers` holds the preload and Lua searchers only. Modules are
  not globals: reading an unset global that names a registered or loaded
  module raises a hint to `require` it; other unset globals read as `nil`.
- `os.exit([code])` ends the running script, either the job or a child VM
  started by `thread.run`: success (`true`, `0` or no code) returns a `null`
  result, any other status fails it with `script exited with status N`. Like
  cancellation, `pcall` only postpones it.
- `os.clock` is the processor time of the job's task, so sleeps, I/O or IPC
  waits do not count; use `time.millis` for elapsed time. Child VMs
  run by `thread.run` execute in the job's task and share its clock, while
  jobs from `thread.start` have their own. This needs FreeRTOS run-time
  statistics with a 64-bit esp_timer counter, as Edge Agent configures;
  other builds keep the C library `clock`.
- `os.tmpname` creates an empty file under `temp_root` and returns its name,
  like POSIX Lua; without `temp_root` it raises its standard error. Edge Agent
  uses the RAM filesystem on PSRAM boards, so these files vanish on reboot and
  cannot be renamed into DATA. `io.tmpfile` fails with `EACCES` because the C library
  places temporary files outside the policy. `os.setlocale` only accepts the C
  locale.
- `command_module` names the Lua module that acts as the command processor;
  Edge Agent sets `"sh"`. `os.execute(command)` calls its
  `execute(command) -> stdout, stderr, status`, writes both texts to the job's
  `io.stdout` and `io.stderr`, and returns `true|nil, "exit", status`.
  `io.popen(command)` runs the command to completion and returns a read-only
  file over its stdout that holds an open-file slot; `close` returns the exit
  status, and mode `"w"` fails with `ENOTSUP`. `sh` captures stdout up to its output limit,
  derived from the job's inline result limit; cut output adds a note on stderr and makes the status 1. Without `command_module`,
  `os.execute()` returns `false`, a command fails with `ENOSYS` and `io.popen`
  raises its standard "not supported" error.
- `debug` contains `traceback` and `getinfo` without option `f`, so a script
  can find its path with `debug.getinfo(1, "S").source`. Function references,
  hooks, locals, upvalues and the registry are withheld because they could
  bypass the stop hook and module isolation.
- `wait` is preloaded in every VM (`local wait = require("wait")`).
  `wait.any(sources, [timeout_ms])` blocks until at least one wait-source
  userdata in `sources` is ready, `timeout_ms` elapses (`nil` or `-1` waits
  within the job deadline; `0` polls once), or the job terminates; it returns
  a ready-set table `{[source] = true}` (empty on timeout).

### Job termination

Cancellation raises `execution cancelled`; a job deadline raises `execution deadline exceeded`. Instruction hooks, unified waits (`claw_lua_wait.h`), and callback dispatch use the same errors, with priority cancel > deadline > `os.exit`. Cancelling a parent job cascades immediately to descendant scopes. Native objects with hardware or producer teardown may attach a LIFO `claw_lua_guard_t` that runs before `lua_close()`. Script `pcall` cannot turn termination into success.

Modules release locks and temporary resources before raising. Per-operation timeouts, service shutdown and IPC cancellation keep their own results. Termination checks do not raise during cleanup. Failed or timed-out jobs log their name and the first error line as a console warning.

Script output follows standard Lua 5.5 and is also kept in the job log ring:

- `print` writes each line unchanged to `stdout`.
- `warn` is on by default and honors `@on`/`@off`. Warnings, including errors
  raised by `__gc` finalizers, go to `stderr` as `Lua warning: ...`.
- A non-string error object is reported through its `__tostring` metamethod, as
  `code: message` for a `{code, message}` table such as `assert(module_call())`
  raises, or as `(error object is a <type> value)`.
- An unprotected error logs `PANIC: unprotected error in call to Lua API (...)`
  before the VM aborts.

`CONFIG_CLAW_LUA_CONSOLE_OUTPUT` (default on) controls the `stdout`/`stderr`
copies; the job log is always written. Native `[native]` diagnostics are mirrored
to the console at Debug level under tag `lua`. Each VM uses a hardware-random
string hash seed.

## Results and logs

The Lua-facing `runtime` module is documented in `components/lua_modules/lua_module_runtime/README.md`.
Job errors carry `error.traceback`; messages keep at most 512 bytes within a 2048-byte total, and
`traceback_truncated` marks shortened output. Protected execution and callbacks can use
`claw_lua_runtime_pcall` to retain a UTF-8-safe, bounded traceback; native bindings opt into scoped
diagnostics through `claw_lua_runtime_log`. These APIs do not capture process-wide ESP logs.

Scripts return a single JSON-compatible value, no value, or (value, nil).
Returning (nil, {code, message}) is a business failure; legacy (nil, error_string)
is normalized into a structured error. Other multiple returns are rejected.
False is a successful value. JSON null and empty container tags are shared
with the JSON module. Large integer IDs must be strings on 32-bit Lua.

The result encoder writes independently of the log ring. Values larger than
the inline limit are streamed into a temporary file; only a fully written and
committed file is published as result_ref. A reference contains path, format,
bytes, expires_after_seconds, and lifetime="runtime".
File quota or I/O failure reports that execution occurred but result delivery
failed; the runtime never retries the script.

Result files remain available after VM exit and job-history eviction, until
their TTL or runtime shutdown. They are temporary, do not survive restart as a
supported reference, and must be copied into a user directory for long-term
retention. The application dedicates the configured results directory to one
runtime instance. Startup clears only runtime-named temporary/result files
there. Active partial files count against the same total quota.

Get, list, and tail allocate owned snapshots; use the corresponding C free API.
Logs have a separate bounded ring. Tail reports a decimal string log_next_seq,
truncation, and log_encoding. UTF-8 text retains embedded NUL; arbitrary bytes
or a read boundary splitting a UTF-8 code point use base64. This avoids silently
shortening the log at a C string terminator.

A request with capture_output also keeps the script's stdout and stderr for its
caller; native diagnostics stay in the log only. It keeps up to
log_bytes (CONFIG_CLAW_LUA_LOG_BYTES), half for the
first bytes and half for the newest. Terminal snapshots report it as `output`,
a UTF-8 string with an omission marker at the cut and `?` for bytes that are not
UTF-8. The Agent tools set it so print output arrives with the result.

## Critical operations

For a critical operation, validate the arguments, push them onto the Lua stack
as a table, then call `claw_lua_runtime_require_approval(L, "system.restart")`
with the relevant API name. The runtime consumes the table. In `lua_exec` and
its synchronous child calls, the VM pauses for up to 60 seconds per operation.
The wait does not count against the script timeout. The host deadline and
cancellation still apply. Approval lets the VM resume and perform that call once.

The host sets `claw_execution_context_t.approval_policy` before submission.

| Policy | Behavior |
| --- | --- |
| `CLAW_APPROVAL_DENY` (default) | Reject with `approval_denied` even when a callback is installed. Used for `lua_run`, router actions, launcher Apps and MCP. |
| `CLAW_APPROVAL_ASK` | Poll `on_approval` for each operation. A missing callback returns `approval_unavailable`, a denial returns `approval_denied`, and a timeout returns `approval_timeout`. |
| `CLAW_APPROVAL_ALLOW` | Proceed without a prompt. Reserved for the console and explicitly trusted native services. |

Synchronous calls share the parent's policy and approval callback. Detached
children inherit the policy except that `ASK` becomes `DENY`. A failed
approval fails the job even if the script ignores the error.

## Validation

`test_apps/runtime_test` covers the runtime on linux and on chips, while
module-specific `test_apps` (`http_test`, `web_search_test`, `llm_inspect_test`,
`runtime_module_test`, `storage_test`, `time_test`) exercise business module
integrations under `tools/test_app/run_linux_tests.py`.

Module registrations belong to the runtime and may carry a private context and destructor. The application binds hardware ownership through the runtime config. Timer-backed button/knob operations share a dispatcher owned by that runtime. Cleanup cannot acquire new hardware claims. Asynchronous children inherit the parent's Lua allocation budget, deadline, and one-way cancellation; their records may outlive the parent VM. Synchronous children stay on the parent's task.

When PSRAM is enabled, the VM and shared-budget buffers allocate from PSRAM first and fall back to ordinary heap on failure; without PSRAM they use ordinary heap directly. Budget accounting, failure rollback, and release rules remain unchanged.

Native modules size scratch memory with `claw_lua_buffer`, which counts against the job's Lua
allocation budget. Large buffers that need heap capabilities or alignment, such as image frames,
come from `claw_lua_alloc_native` outside that budget: it keeps `CONFIG_CLAW_LUA_NATIVE_RESERVE_BYTES`
free in the requested heap (512 KiB on PSRAM boards), collects the calling VM's garbage once before
refusing, and advances the collector by each allocation so unreachable buffers are freed promptly.

The application uses this runtime for every registered Lua module and the four
Rust firmware tools. Router scripts and console jobs submit directly through its
native API. `thread` uses structured results and scoped synchronization objects;
synchronous children stay on the parent task and asynchronous children share the
parent allocation budget and cancellation ancestry.
The thread ESP-IDF test App compiles independently of business services.
