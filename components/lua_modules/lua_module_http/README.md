# HTTP client

`local http = require("http")` provides `http.request(options)` for allowlisted HTTP(S) endpoints.

```lua
local response, err = require("http").request({url="https://example.com/data", max_bytes=32768})
if not response then return nil, err end
return {status=response.status, body=response.body}
```

Options: required `url`; `method` (GET by default, POST/PUT/PATCH/DELETE/HEAD);
`headers` (string map); `body` (binary string, at most 256 KiB, no GET/HEAD body);
`timeout_ms` (1..120000, default 15000); `max_bytes`; optional `output_path` under DATA.
The timeout is also bounded by the calling job deadline.

Returns `{status, bytes, headers={{name,value},...}, body}` or, when downloading,
`{status, bytes, headers, output_path}`. Duplicate response headers remain separate.
Non-2xx responses are returned with their status; transport, policy, size and storage failures
return `nil, {code, message}`. Invalid arguments raise Lua errors. Responses are never silently
truncated. Empty bodies are empty strings. Binary bodies may be processed in Lua; use a file
for binary output that cannot be represented as UTF-8 JSON.

In-memory responses default to 64 KiB and may be capped at 256 KiB. Response buffers count
against the job's shared Lua allocation budget. TLS/socket allocations belong to ESP-IDF and
are separate from that budget. Response headers have an 8 KiB bound.
File downloads default to 8 MiB and may be capped at 2147483647 bytes. Downloads stream to
an exclusive temporary file, flush and close it, then rename it to the destination. A failed
request removes its temporary file. Existing destinations are only replaced when the mounted
filesystem supports replacement by rename; FAT may reject it. Use a unique destination for
portable behavior. Concurrent writers must use different destinations.

Every redirect (at most five) is checked against the host allowlist. Credentials in URLs,
HTTPS downgrades, and cross-origin redirects carrying custom headers or a request body are
rejected. Host, Content-Length and Transfer-Encoding are transport-owned request headers.
The allowlist is configured at boot and cannot be expanded by Lua.

Requests block the current job; parallel jobs use independent clients. No transport retry is
performed. Cancellation is checked around network events; an in-flight DNS/TLS/socket wait
can delay cancellation until its configured timeout. All owned resources are released on Lua
errors, allocation failure, cancellation and VM exit.

```lua
local storage = require("storage")
return require("http").request({url="https://example.com/file.bin",
  output_path=storage.join_path(storage.get_root_dir(), "download.bin"), max_bytes=1048576})
```

Host policy updates apply to the next request. Each in-flight request retains its own policy snapshot; no Lua VM restart is needed.
