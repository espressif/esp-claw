# Runtime Lua module

`local runtime = require("runtime")` exposes execution identity and discovery.

- `runtime.context()` returns a fresh table with source, job_id, principal,
  session_id, agent_id, turn_id, request_id and any channel/chat_id/correlation_id/tool_call_id
  supplied by the host. File jobs also include `script_path`, the absolute path
  of this VM's script; inline code omits it. Numeric identifiers are decimal strings. Changing this
  table does not change authority, resource limits or routing identity.
- `runtime.modules()` returns an array of the registered native modules and Lua
  libraries in the configured require directories. Each entry has name, kind
  (`native` or `lua`), optional source path, and documentation when bundled docs
  are available. Native registrations and earlier directories take precedence.
  Discovery is bounded to 256 entries and 8 directory levels; it does not execute
  the modules. A listing is a current filesystem view, not a dependency snapshot.

Read the returned documentation paths with `io.open`. Libraries can
change between discovery and loading. Module loading still applies the runtime's
script size and VM allocation limits. This module does not disclose credentials.

## Preflight and tests

`runtime.check({code=...})` or `runtime.check({path=...})` compiles text Lua without
executing it, loading its dependencies or claiming hardware. Exactly one input is
required. Success returns `{valid=true,bytes,path}`; failure returns `nil,detail`.
Syntax details include `code="syntax_error"`, `message`, `path` and `line` when
reported by Lua. Path authority, script size and the current job memory budget
apply. Syntax success does not prove module availability or hardware behavior.

`require("agent_test")` provides `validate(args,schema)` and `run({code|path,cases,
schema?,modules?})`. Read [agent_test](lib/agent_test.md) for input schemas,
assertions and explicit module doubles. Submit tests with a finite `timeout_ms`.

`require("arg_schema")` parses and validates script arguments; read
[arg_schema](lib/arg_schema.md).

## Shell commands

`require("sh")` runs a small POSIX shell subset with commands such as `ls`, `grep`,
`find`, `tail`, `tasks` and `ping`, pipes, `;`, `&&`, `||` and file redirection.
`run(command)` returns the text output, and `execute(command)` returns stdout, stderr
and the exit status. It also provides exact-text file edits with `edit(path, old, new)`.
Read [sh](lib/sh.md) for the supported commands, options and limits.

## Diagnostics

`runtime.diagnostics({job_id?,since_seq?,max_bytes?})` returns `{job,logs}` for the
selected job (default: current job), using the same ownership and retained-history
rules as `lua_jobs`. `since_seq` is a uint64 decimal string; `max_bytes` is 1–16384,
default 4096, and is also limited by the host log ring. The snapshots are acquired
separately; a running job can advance between them. `logs` contains `log`,
`log_encoding`, `log_next_seq` and `log_truncated`.

Execution errors preserve a bounded traceback in `error.message` and, when
available, `error.traceback`; `traceback_truncated` marks shortened output. Error
messages keep at most 512 bytes so the call chain fits the 2048-byte total bound.
The entry `path`, `correlation_id` and `tool_call_id` are included in job snapshots.
Existing error codes distinguish execution, business, timeout, cancellation and
result delivery failures. LVGL callback failures are recorded in the UI job log
with their traceback; callbacks continue to use the owning UI job.

Integrated native diagnostics currently cover HTTP request begin/completion,
screenshots and synthetic LVGL events/callbacks.
They omit request URLs, headers, bodies and file contents. This is not a global
ESP log capture. Native modules can opt in through `claw_lua_runtime_log` and use
`claw_lua_runtime_pcall` for protected callback tracebacks.

## Capabilities and resource ownership

`runtime.capabilities()` returns `{modules,resource_query_supported,limits}`. Module
entries retain the discovery fields and add `readiness="unknown"` with a reason:
listing or compiling a module does not initialize it or probe hardware. The `limits` table reports the actual job/concurrency, script/argument/VM/result/log
budgets, default timeout and nesting limit; counters beyond Lua integer range use
decimal strings. Check
the module's own APIs for service configuration and hardware readiness.
For display conflicts, `display.status()` and `lvgl.status()` expose their
current owner job without claiming the screen, including Lua presenters whose
logical ownership is separate from the board driver's registry claims.

`runtime.resources(resource?)` returns up to 256 registered resource/owner rows.
Each row has `resource`, `owner`, `policy` (`shared`/`exclusive`), `users`, and
`available` (unclaimed or shareable). Owners using runtime job tags also supply
`job_id`. Availability only describes registry claims, not electrical readiness.
The read-only query does not acquire, release, stop or steal resources. Occupancy
metadata is device-wide; it does not grant access to another job's logs or UI.
An absent registry returns `nil,{code="not_supported",message}`; an unknown key
returns `not_found`. Concurrent registry growth can return `busy`; repeat only
the query. Results remain subject to the calling job's allocation budget.
