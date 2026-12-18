# MCP client

`local mcp = require("mcp_client")` discovers LAN MCP services and calls Streamable HTTP servers.

## API

| Function | Purpose |
| --- | --- |
| `mcp.discover(options?)` | Discover LAN MCP services; return the discovery object or `nil, err`. |
| `mcp.list_tools(options)` | List a server's tools, including its next page cursor. |
| `mcp.call_tool(options)` | Call a remote tool; return its complete result or `nil, err`. |

## Behavior

It does not register remote tools in the model's tool list.

## Details

```lua
local mcp = require("mcp_client")
local tools, err = mcp.list_tools({server_url="http://esp-claw.local:18791"})
if not tools then return nil, err end
return tools
```

- `discover({timeout_ms=3000, include_self=true})` returns the mDNS discovery object.
- `list_tools({server_url, endpoint="mcp", cursor?, timeout_ms=20000,
  max_response_bytes=32768})` returns the server's result object, including
  `tools` and `nextCursor`. Pass that cursor explicitly to fetch another page.
- `call_tool({server_url, endpoint="mcp", tool_name, arguments={},
  timeout_ms=20000, max_response_bytes=32768})` returns the entire result object,
  including structured content and media descriptions.

Failures return `nil, {code, message}`. A remote `isError=true` returns
`nil, {code="remote_error", message, result=<complete remote result>}`.
JSON-RPC errors include `rpc_code`. Invalid Lua argument types raise an error.
Calls have no automatic retry, since a failed exchange may already have caused
a remote side effect.

The host injects an HTTP host allowlist; it cannot be relaxed by a script.
`server_url` is an HTTP(S) base URL without a query or fragment; `endpoint` is
appended as a path. Redirects are rejected. TLS uses the firmware certificate
bundle. Each call initializes its own MCP session and releases its connection
and SDK objects before returning. No Lua cleanup is required. Session DELETE
is attempted within the remaining deadline (at most 1 s); unsupported or
interrupted cleanup leaves expiry to the remote server.

Only one operation may run per registered module; concurrent calls return
`busy`. The Lua job's deadline and cancellation apply to the exchange, and
body/SSE buffers share its memory budget. Cancellation of a blocked socket
waits for the next SDK event or socket timeout. Discovery waits at most 10 s
and checks cancellation after the mDNS query. HTTP timeout is at most 120 s
and is capped by the job's remaining time.

The SDK's 16-bit message length imposes a **65,535 byte** maximum per HTTP
response, including SSE framing/notifications. `max_response_bytes` can lower
this limit. Headers are limited to 8 KiB, arguments to 16 KiB, JSON depth to
16 and structural tokens to 4096. Oversized responses fail explicitly; they
are never silently truncated. Lua and native buffer budgets can impose a
lower effective limit. cJSON-owned SDK trees have a separate, bounded peak
under these wire limits. NUL-containing JSON strings are rejected at this SDK
boundary; the ordinary Lua JSON module still supports them. Use remote
pagination or remote file/object references for larger results.

Supported negotiated protocol versions: `2025-03-26`, `2025-06-18`,
`2025-11-25`. The client accepts JSON responses and streamed SSE responses to
POST requests. It does not maintain a separate GET subscription stream.
