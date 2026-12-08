# Native MCP service

`claw_mcp_server` owns copied exports, the HTTP listener and bounded client sessions.
It borrows the application Lua Runtime and mDNS handle. Lua bindings borrow the
stable service reference. Start development listening only after Runtime/module
initialization. Stop HTTP ingress, cancel session jobs, then let application
shutdown drain Runtime before deleting borrowed objects.

The server uses a bounded native JSON-RPC/Streamable HTTP adapter rather than the
MCP SDK's engine, task store or context-free callbacks. `mcp_protocol` still owns
the shared bounded JSON parser and the client's SDK dependency. Exported scripts
and development starts submit existing Runtime jobs with immutable host context;
no transport thread waits indefinitely for execution. Queries and cancel can run
while all execution slots are occupied.

HTTP's task serializes session and workspace operations. The control mutex guards
start/stop/registration and is not held during requests. Runtime synchronizes its
own jobs. Inspection calls execute fixed read-only code on the caller task through
Runtime's production VM and allocation/deadline handling; the host must quiesce
inspection before stopping/deleting Runtime. They never execute provided user code.

The host may select `http_stack_in_psram` for the 12 KiB HTTP stack, provided the
platform supports external task stacks and cache-safe Flash writes: the task
uploads files and creates query VMs that may access Flash. Edge Agent sets it from
`CONFIG_APP_MCP_STACK_PSRAM`, which defaults on when PSRAM, external task creation
and Flash auto-suspend are enabled. There is no internal fallback on PSRAM exhaustion. Task control blocks and synchronization
remain internal; ordinary heap placement follows the board's allocator policy.

On listener stop, removing the mDNS advertisement also frees the owned SDK
responder under the shared discovery mutex. Subsequent client discovery can
restart it. Mosaico's board-only SDK patch owns protocol state within the
responder allocation, allocates task control dynamically with FreeRTOS WithCaps,
and keeps its root in external BSS; it adds no internal static storage.

Edge Agent builds the server with `CONFIG_APP_MCP_SERVER` and development tools
with `CONFIG_APP_MCP_DEVELOPMENT`; the host starts the listener after Lua Runtime
initialization. Development tools preserve the trusted-LAN policy; no OAuth,
public-network authentication or 2026 protocol profile is claimed.
See the component README for wire behavior, ownership and resource bounds.

App development borrows the application's `claw_app_service` alongside Runtime.
Launcher and MCP share that service for registered-entry startup and exclusive
display jobs. The service serializes package mutations against starts and refuses
to modify active packages. App registry owns manifest validation and locked
rename-based commits; MCP owns bounded session staging and transport encoding.
MCP job contexts stay scoped to their session, while Launcher retains its own
host identity. There is no separate App worker or transport-owned App registry.

## Verification

```sh
python3 tools/test_app/run_linux_tests.py components/lua_modules/lua_module_mcp_server/test_apps/mcp_server_linux_test
python3 tools/mcp_device/verify.py http://DEVICE_IP --report /tmp/mcp-verification.json
```

The device script performs real uploads, syntax checks, saturated-worker queries,
logs, cancellation, timeout, traceback and paginated Unicode-result checks, and
confirms an unchanged Boot ID.
