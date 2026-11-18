# MCP App and Lua development server

The application owns this native C Streamable HTTP server and borrows the existing
Lua Runtime. It does not create another scheduler, tool worker, or Lua callback
registry. The endpoint is the host-configured `/mcp` (default port 18791).

## Development mode

Build with `CONFIG_APP_CLAW_MCP_SERVER=y` and explicitly opt in with
`CONFIG_APP_CLAW_MCP_DEVELOPMENT=y`. The host starts the listener after Lua Runtime
initialization when the `mcp_server_enabled` service setting is true. The runtime
service switch can stop/resume the listener without a reboot. Development mode
is off by default; it retains the existing **unauthenticated trusted-LAN policy**.
It is not an OAuth endpoint and must not be exposed as a public development service.
Browser Origin headers are rejected.

`CONFIG_APP_CLAW_MCP_STACK_PSRAM` places the 12 KiB HTTP task stack in PSRAM;
it defaults on when PSRAM, external task stacks and Flash auto-suspend are enabled.
Flash auto-suspend is required because this task uploads files and creates query
VMs that may access Flash. Other configurations retain the internal stack.
PSRAM stack allocation failure fails listener startup without an internal fallback.
FreeRTOS task control blocks, synchronization and some network control state
still consume internal RAM. The host's native config selects the stack policy
with `http_stack_in_psram`; it must ensure the same platform prerequisites.

Mosaico additionally allocates mDNS protocol state and scratch buffers dynamically
in PSRAM for the responder lifetime, with its singleton root in external BSS.
Task control blocks and synchronization are allocated dynamically in internal RAM.
Stopping this listener releases the shared mDNS responder; a later discovery
query restarts it under the discovery object's mutex. This removes MCP/mDNS
internal static storage without eliminating their active internal heap usage.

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
App startup is shared with Launcher; development tools do not create a separate
App scheduler. Installed packages persist independently of the MCP session.

| Tool | Behavior |
| --- | --- |
| `device.describe` | Development guide, roots, Lua/firmware versions and transport/file limits. |
| `lua.modules` | Actual Runtime limits, module/library discovery and documentation paths; readiness remains unknown until the module's own APIs establish it. |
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
source byte lengths and SHA-256 hashes. The same build-generated catalogue feeds
both external clients and the device's builtin module documentation; it can include
docs for a disabled module, so Runtime discovery remains authoritative.

Resources expose `espclaw://lua/guide` and `espclaw://app/{quickstart,spec,guide,example}`
when App development is available. Read `espclaw://lua/docs/{module}` for a
document up to 32 KiB, `/sections` for its JSON section list or `/sections/{section}`
for a specific section. The matching tools retain 8 KiB content pagination;
section offsets are relative to the section start. Introspection and compilation use a fixed, read-only managed VM
on the HTTP task with a one-second deadline and the normal Lua allocation budget;
they do not consume worker slots or retained job history.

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

`require("mcp_server")` still exports existing Lua files. Registrations survive the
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
reader scripts. This replaces the old blocking-until-complete call behavior.

`start()` and `stop()` return status objects. An MCP job cannot stop its own server.
Disabled services return `nil,{code="unavailable",message}`. Invalid Lua types
raise errors; other failures return `nil,{code,message}`. The host owns lifecycle,
HTTP ports and discovery identity; bindings borrow a stable service reference.

## Verification

```sh
python3 components/lua_modules/lua_module_mcp_server/test_host/native/run_tests.py
python3 components/build_support/lua_module_builder/test_host/test_reference_index.py
python3 tools/mcp_device/verify.py http://DEVICE_IP --report /tmp/mcp-verification.json
```

The host suite uses production Lua Runtime, native HTTP/protocol code and ASan/UBSan
with only HTTP sockets, mDNS and ESP services doubled. The device suite performs
real uploads, syntax checks, saturated-worker queries, logs, cancellation, timeout,
traceback and paginated Unicode-result checks, and confirms an unchanged Boot ID.
