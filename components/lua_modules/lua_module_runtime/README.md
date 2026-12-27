# Runtime Lua module

`local runtime = require("runtime")` exposes execution identity, module discovery, syntax checks, resource ownership and POSIX regular expressions.

## API

| Function | Purpose |
| --- | --- |
| `runtime.context()` | Return the current job identity and result size limit. |
| `runtime.modules()` | List available native modules and Lua libraries with documentation paths. |
| `runtime.check(options)` | Compile code or a file without running it; return validity or `nil, detail`. |
| `runtime.resources(resource?)` | List resource ownership, or query one resource; return `nil, err` on failure. |
| `runtime.regex(pattern, options?)` | Compile a POSIX regular expression; return a regex object or `nil, err`. |
| `regex:find(text, init?)` | Return `first, last, captures...` of the leftmost-longest match, or `nil`. |
| `regex:groups()`, `regex:close()` | Count `( )` groups; free the compiled expression. |
| `require("sh")`, `require("agent_test")`, `require("arg_schema")` | Reusable Lua libraries; see [sh](lib/sh.md), [agent_test](lib/agent_test.md) and [arg_schema](lib/arg_schema.md). |

## Identity and discovery

- `runtime.context()` returns a fresh table with source, job_id, principal,
  session_id, agent_id, turn_id, request_id and any channel/chat_id/correlation_id/tool_call_id
  supplied by the host, and `max_inline_result_bytes`, the largest JSON-encoded result returned
  inline before it becomes a result file reference. File jobs also include `script_path`, the absolute path
  of this VM's script; inline code omits it. Numeric identifiers are decimal strings. Changing this
  table does not change authority, resource limits or routing identity.
- `runtime.modules()` returns an array of the registered native modules and Lua
  libraries in the configured require directories. Each entry has name, kind
  (`native` or `lua`), optional source path, and `documentation`, the path of the
  bundled doc file when one exists. Native registrations and earlier directories take precedence.
  Discovery is bounded to 256 entries and 8 directory levels; it does not execute
  the modules or probe hardware. A listing is a current filesystem view, not a dependency snapshot.

To learn a module, find it in `runtime.modules()` and read its `documentation` file with `sh`:

```lua
for _, m in ipairs(require("runtime").modules()) do
    if m.name == "storage" then return require("sh").run("cat " .. m.documentation) end
end
```

Libraries can change between discovery and loading. Module loading still applies the runtime's
script size and VM allocation limits. Check a module's own APIs for service configuration and
hardware readiness. This module does not disclose credentials.

## Preflight

`runtime.check({code=...})` or `runtime.check({path=...})` compiles text Lua without
executing it, loading its dependencies or claiming hardware. Exactly one input is
required. Success returns `{valid=true,bytes,path}`; failure returns `nil,detail`.
Syntax details include `code="syntax_error"`, `message`, `path` and `line` when
reported by Lua. Path authority, script size and the current job memory budget
apply. Syntax success does not prove module availability or hardware behavior.

## Resource ownership

`runtime.resources(resource?)` returns up to 256 registered resource/owner rows.
Each row has `resource`, `owner`, `policy` (`shared`/`exclusive`), `users`, and
`available` (unclaimed or shareable). Owners using runtime job tags also supply
`job_id`. Availability only describes registry claims, not electrical readiness.
The read-only query does not acquire, release, stop or steal resources. Occupancy
metadata is device-wide; it does not grant access to another job's logs or UI.
An absent registry returns `nil,{code="not_supported",message}`; an unknown key
returns `not_found`. Concurrent registry growth can return `busy`; repeat only
the query. Results remain subject to the calling job's allocation budget.
For display conflicts, `display.status()` and `lvgl.status()` expose their
current owner job without claiming the screen, including Lua presenters whose
logical ownership is separate from the board driver's registry claims.

## Regular expressions

`runtime.regex(pattern, options?)` compiles POSIX extended syntax, or basic syntax with
`{basic=true}`; `{icase=true}` ignores case, and other option keys raise an error. Both syntaxes
also accept `\d`, `\w`, `\s` and their negations, `\b`, `\<` and `\>`, with `\d`, `\w` and `\s` also
inside `[ ]`, and basic syntax the GNU `\|`, `\+` and `\?`. Back-references, lookaround, `(?...)` groups and lazy
quantifiers return `nil, {code="invalid_pattern", message}`, as do patterns over 512 bytes and
nested `{n,m}` counts that multiply past 256.

Each VM can hold up to 16 compiled expressions with a combined cost of 8192. Each expression costs its translated byte length multiplied by its largest nested repeat product. If either limit is exceeded after garbage collection, compilation returns `nil, {code="resource_limit", message}`. Use `<close>` to release expressions promptly.

```lua
local re <close> = assert(require("runtime").regex("([a-z]+)=(\\d+)"))
local first, last, key, value = re:find("speed=42")  -- 1, 8, "speed", "42"
```

- `regex:find(text, init?)` searches from byte `init` (default 1) and returns the 1-based match
  bounds, then up to 9 captures; a group that did not take part is `false`. `^` matches only at the
  start of `text`, never at `init > 1`. Text may contain NUL bytes.
- `regex:groups()` returns the number of `( )` groups.
- `regex:close()` frees the compiled expression; later calls raise an error. Garbage collection and
  `<close>` also free it.

Matching runs to completion without checking the job deadline; keep patterns simple on long text.

## Bundled Lua libraries

- [sh](lib/sh.md): POSIX shell subset for inspecting the device and handling files.
- [agent_test](lib/agent_test.md): argument validation and assertion cases with explicit module doubles.
- [arg_schema](lib/arg_schema.md): script argument parsing and validation.
