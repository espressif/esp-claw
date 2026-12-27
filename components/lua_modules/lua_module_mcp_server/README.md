# MCP App and Lua development server

The device serves Streamable HTTP MCP at `/mcp` (default port 18791); `local server = require("mcp_server")` controls script exports and service availability.

## API

| Function | Purpose |
| --- | --- |
| `server.register_script(opts)` | Export an existing Lua script as a named MCP tool. |
| `server.start()` | Start the service and return its status. |
| `server.stop()` | Stop the service and return its status. |

## Development mode

Development tools are present only when the firmware includes them, and the
listener runs while the `mcp_server_enabled` service setting is true; changing
the setting stops or resumes it without a reboot. Development mode is an
**unauthenticated trusted-LAN endpoint**. It is not an OAuth endpoint and must
not be exposed as a public development service. Browser Origin headers are rejected.

Connect a Streamable HTTP MCP client to `http://DEVICE_IP:18791/mcp`. The supported
protocol versions are `2025-03-26`, `2025-06-18`, and `2025-11-25`. Initialize once,
send `notifications/initialized`, and retain the negotiated `MCP-Protocol-Version`
and `Mcp-Session-Id` headers. This bounded profile supports JSON POST and session
DELETE; GET subscriptions and MCP Tasks are not advertised. It does not claim
support for the different `2026-07-28` protocol lifecycle.

Read `device.describe`, then `lua.modules`, then `lua.reference` for each imported
module before authoring scripts. Module presence is not hardware readiness.

For a photo App, use `app.reference({topic="quickstart"})` for structured files,
JPEG upload requirements and device preflight. For other Apps, use `app.reference`
(`spec`, `guide`, `example`) and the
`app.begin/upload/files/validate/install/start/status/logs/stop/remove/discard`
workflow. `app.list` inspects installed packages and their revisions. The App
module README defines file budgets, update preconditions, lifetime and recovery.
Installed packages persist independently of the MCP session.

| Tool | Behavior |
| --- | --- |
| `device.describe` | Development guide, roots, Lua/firmware versions and transport/file limits. |
| `lua.modules` | Actual Runtime limits plus `runtime.modules()` entries with documentation paths; a listed module is not proven ready until its own APIs establish it. |
| `lua.reference` | Read firmware-matched docs or examples. `kind="sections"` with `module` lists section IDs; pass `section` to read one section. `kind="index"` lists references and `kind="example"` reads an indexed example `path`. |
| `lua.probe` | `{topic="display"}` reports shared display readiness and exclusive use without opening the screen. |
| `lua.upload` | Stage `{name,content,offset?,final?}` in the session's DATA workspace. Offsets and the 8192-byte chunk bound count UTF-8 bytes. Final defaults to true. Start at offset zero; append only at `next_offset`. |
| `lua.check` | Compile a published `{path}` without executing it, loading dependencies or acquiring hardware. |
| `lua.start` | Submit `{path,args?,name?,timeout_ms?}` and immediately return `{job_id,status="accepted"}`. Args must be an object. Default timeout comes from Runtime; explicit zero is cancel-only. Maximum explicit timeout is 120000 ms. |
| `lua.jobs` | List owned jobs or get `{job_id}`; retained-history eviction applies. Querying a failed job returns its error as data. |
| `lua.logs` | Read `{job_id,since_seq?,max_bytes?}`; retain decimal-string `log_next_seq`. Check encoding and `log_truncated`. |
| `lua.cancel` | Cooperatively cancel `{job_id}`; poll until terminal status to confirm cleanup. Prior side effects are not undone. |
| `lua.result` | Read a large result by owned `{job_id,offset?,max_bytes?}`; no arbitrary result path is accepted. |
| `lua.remove` | Remove an owned published `{path}` after all session jobs finish. |

`lua.reference` uses byte offsets for content and item offsets for `kind="index"`.
Index pages hold up to 16 entries. Content/result pages default to 8192 bytes and
return `next_offset` and `has_more`; follow that cursor on a UTF-8 boundary. A
range too small to contain the next character fails explicitly. References include
source byte lengths and SHA-256 hashes. The catalogue can include docs for a
disabled module, so Runtime discovery remains authoritative.

Resources expose `espclaw://lua/guide` and `espclaw://app/{quickstart,spec,guide,example}`
when App development is available. Read `espclaw://lua/docs/{module}` for a
document up to 32 KiB, `/sections` for its JSON section list or `/sections/{section}`
for a specific section. The matching tools retain 8 KiB content pagination;
section offsets are relative to the section start. Introspection and compilation
have a one-second deadline and the normal Lua allocation budget; they do not
consume worker slots or retained job history.

## File and task ownership

`lua.upload` accepts simple `.lua` filenames. Its uploads are at most 65536 bytes and each
session workspace admits 32 files, including staging files. Upload never overwrites
a published version: finalization renames a `.part` file to a unique published
path and returns its CRC32 content revision. Earlier versions remain intact on
staging failure. Run/check/remove accept only published paths returned for the
current session. SYSTEM, App and Skill packages are not upload destinations.
Workspace files survive session expiry for recovery and are not automatically
removed; clean up owned files with `lua.remove` before DELETE, or use authorized
DATA storage maintenance after the session is gone. CRC32 is a revision hint,
not an authenticity check.

Accepted jobs are independent of individual HTTP connections. There are eight
random sessions with a ten-minute idle TTL; a later request reclaims expired
sessions. Session DELETE, reclamation and server stop cancel owned jobs and
children. Job/log/result access is scoped to the host-assigned principal/session.
Lua storage still follows ordinary SYSTEM/DATA policy; workspaces do not sandbox
arbitrary DATA access by scripts. Results over 4 KiB use Runtime's expiring result
store and can be read with `lua.result` before their owning job/history expires.
Requests are bounded to 16 KiB and JSON depth/token limits. No operation is retried
automatically; if a submission reply is lost, inspect jobs before submitting again.

## Explicit script exports

`require("mcp_server")` exports existing Lua files. Registrations survive the
registering VM and are restored by a startup workflow after reboot:

```lua
local server = require("mcp_server")
local storage = require("storage")
local registered, err = server.register_script({
    name="greet", description="Return a greeting", properties={"name"},
    path=storage.join_path(storage.get_root_dir(), "scripts/greet.lua"),
    timeout_ms=10000,
})
if not registered then return nil, err end
return server.start()
```

Register while stopped. Names are unique and cannot shadow development tools;
at most 16 exports and six optional string properties per export are supported.
Timeout is 1..120000 ms. Unknown/duplicate/non-string arguments are rejected.
The script receives global `args` and returns ordinary Lua values. Script exports
wait at most 20 ms, then return a Runtime snapshot; nonterminal status is acceptance,
not completion. Development clients inspect it with `lua.jobs`; deployments without
development tools can explicitly export their own scoped `thread.get/tail/stop`
reader scripts.

`start()` and `stop()` return status objects. An MCP job cannot stop its own server.
Disabled services return `nil,{code="unavailable",message}`. Invalid Lua types
raise errors; other failures return `nil,{code,message}`.
