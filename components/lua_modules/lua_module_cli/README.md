# CLI module

`require("cli")` runs commands explicitly registered by the host. The default
application registers `version` and `memory` diagnostics; query `cli.commands()`
for the actual allowlist. A host can add commands using `lua_cli_register_command`.

```lua
local result, err = require("cli").run("version")
if not result then return nil, err end
return result
```

- `commands()` returns an array of `{name, description, usage}`.
- `run(command_line)` returns `{exit_code=0, stdout, stdout_encoding}`. The line
  is limited to 1024 bytes and 16 arguments, including the command name. Single
  and double quotes group arguments; backslash escapes the following byte.
  Unclosed quotes, dangling escapes and NUL bytes are rejected. Parsing performs
  no shell expansion. `;`, pipes and substitutions have no execution semantics.

Failures return `nil, {code, message}`. A nonzero command exit code returns
`command_failed`. An output limit failure returns `output_too_large` with
`truncated=true`, `exit_code`, and the captured prefix. Both success and output
errors include `stdout_encoding="utf-8"` or `"base64"`, so invalid binary
bytes and a partial UTF-8 character at the limit remain lossless.

Only one command runs per module. Concurrent or recursive calls return `busy`.
The host configures command capacity (at most 64) and output capacity (at most
64 KiB; the application uses 4 KiB). Output capacity is allocated before dispatch
from the job's shared native-buffer budget. Metadata allocation is separately
bounded by the host's command capacity.

Host callbacks receive their own `FILE *` through `lua_cli_call_output(call)`
and must write to that stream. They use `lua_cli_call_stop_requested(call)` in
long operations and can read immutable identity via `lua_cli_call_context`.
The call, stream, argv and identity are borrowed only for the callback duration.
Configuration/command strings are copied; callback `user_ctx` is borrowed until
runtime shutdown. Callbacks must not retain these per-call pointers or delete
the executing task. Cancellation is cooperative; arbitrary blocking native
code cannot be forcibly interrupted.

The registry invokes its copied callbacks with an owned argument array. It
does not use ESP console's shared parsing buffer, replace process stdout/stderr,
or collect unrelated task logs. Existing console handlers must be adapted to
accept this explicit output stream and synchronize their own shared resources
before being added to the allowlist. This also works with ESP-IDF Picolibc,
whose ordinary stdout pointer is global.

Host tests: `python3 components/lua_modules/lua_module_cli/test_host/run_tests.py`.
