# MCP script server

`require("mcp_server")` exports Lua script files as MCP tools. The host owns
the service. Registrations and connections survive the registering VM's exit.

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

The referenced script reads `args.name` and returns a normal Lua value. It is
loaded at each call, so subsequent calls observe an atomically replaced script.

- `register_script({name, description, path, properties={}, timeout_ms=60000})`
  copies the definition and returns `{name, status="registered"}`. Register
  while stopped. Names are unique; at most 16 tools and six string properties
  per tool. Name/property names accept letters, digits, `.`, `_`, `-` (63 bytes);
  description is at most 511 bytes and path at most 255 bytes. All properties
  are optional strings; absent properties are absent from `args`. Unknown,
  duplicate or non-string arguments are rejected. Timeout is 1..120000 ms.
- `start()` returns `{status="started"}` after HTTP and mDNS have started.
- `stop()` cancels the active request and joins the HTTP handler, returning
  `{status="stopped"}`. An exported MCP job cannot stop its own server (`busy`).
  Closing idle/partial HTTP connections can wait for SDK socket timeouts (2 s).

When the host disables the server, all methods return `nil` with code
`unavailable`. The host can change the switch at runtime. Bindings borrow a stable reference; disable drains borrowers and stops requests while retaining exports. Re-enable resumes a previously running server; first use still requires script registration.

Failures return `nil, {code, message}`; invalid Lua types raise errors. There
are no VM-owned callbacks or closures to retain. Definitions are in memory;
use a startup script to restore exports after reboot. Ports and mDNS identity
are configured by the host, not by caller-supplied Lua identity fields.

The HTTP endpoint accepts JSON POST and session DELETE. GET subscription
streams and MCP task augmentation are not supported. The server has eight
random sessions with a ten-minute idle TTL; initialized clients must send
their `Mcp-Session-Id` and negotiated `MCP-Protocol-Version` headers. Requests
are serialized and bounded to 16 KiB. Browser `Origin` headers are rejected;
this is the existing unauthenticated LAN service, not an OAuth endpoint.

Each call submits a job with host-assigned `source="mcp"`, principal and
session id. Job inspection, cancellation and result-file reads are limited to
that session. Client disconnect, server stop and request deadline cancel the
job and its children; native IO releases resources at its own cancellation
checkpoints. Failed/cancelled calls may already have produced side effects and
are not retried. Results use the runtime's structured snapshot in MCP
`structuredContent`, with explicit `isError` for failed jobs. Values exceeding
4 KiB use the runtime's session-scoped result reference; exporting a reader
script is an explicit choice if remote clients need the entire file.
