# HTTP client

`local http = require("http")` requests allowlisted HTTP(S) endpoints.

## API

| Function | Purpose |
| --- | --- |
| `http.request(options)` | Request an allowlisted HTTP(S) URL; return a response table or `nil, {code, message}`. |

## Details

```lua
local response, err = require("http").request({url="https://example.com/data", max_bytes=32768})
if not response then return nil, err end
return {status=response.status, body=response.body}
```

| Option | Meaning |
| --- | --- |
| `url` | Required HTTP(S) URL. |
| `method` | GET by default. Also supports POST, PUT, PATCH, DELETE and HEAD. |
| `headers` | String map. |
| `body` | Binary string up to 256 KiB. Omit for GET and HEAD. |
| `timeout_ms` | Total request budget across redirects. Defaults to 15000. Accepts 1–120000 for an in-memory response and 1–2147483647 with `output_path`. The remaining Lua job deadline can shorten it. |
| `io_timeout_ms` | Timeout for blocking network I/O, in the range 1–120000 with a default of 120000. It is capped by the remaining request budget. Set a shorter value to detect a stalled connection earlier. |
| `max_bytes` | Maximum response body size. |
| `output_path` | Optional destination under writable DATA. The parent directory must already exist. |

Returns `{status, bytes, headers={{name,value},...}, body}` or, when downloading,
`{status, bytes, headers, output_path}`. Duplicate response headers remain separate.
Non-2xx responses are returned with their status; transport, policy, size and storage failures
return `nil, {code, message}`. Invalid arguments raise Lua errors. Responses are never silently
truncated. Empty bodies are empty strings. Binary bodies may be processed in Lua; use a file
for binary output that cannot be represented as UTF-8 JSON.

Pass `nil, err` back to the Agent to retain the structured error. `host_denied`
and `redirect_denied` are allowlist or origin policy failures.
`response_too_large` identifies either the response header limit or the body
limit in its message. Only the body limit is controlled by `max_bytes`.
`timeout` identifies an expired request budget. `transport_error` includes
the SDK error name for a network failure.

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

Requests block the current job. Parallel jobs use independent clients.
Cancellation is checked around network events. An in-flight DNS, TLS or socket
wait can delay cancellation. Failed downloads clean up their temporary files.
The module does not implement automatic retry or resume.

For a slow file download, give the Lua job more time than the HTTP request.
For example, submit this with `lua_exec.timeout_ms = 660000`, or save the code
as a Lua file and submit it with `lua_run.timeout_ms = 660000` for background work.
Resolve the writable root with `storage`.

```lua
local storage = require("storage")
local path = storage.join_path(storage.get_root_dir(), args.filename)
local response, err = require("http").request({
  url = args.url,
  output_path = path,
  timeout_ms = 600000,
  io_timeout_ms = 20000,
  max_bytes = 2 * 1024 * 1024,
})
if not response then return nil, err end
if response.status ~= 200 or response.bytes == 0 then
  os.remove(response.output_path)
  return nil, {code = "unexpected_response",
               message = ("Expected a nonempty full response, got HTTP %d (%d bytes)")
                 :format(response.status, response.bytes)}
end
return {path = response.output_path, bytes = response.bytes}
```

Supply an allowlisted URL and a new filename in `args`.

Host policy updates apply to the next request. Each in-flight request retains its own policy snapshot; no Lua VM restart is needed.
