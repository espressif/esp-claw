# Web search

Search the configured web provider through `local web_search = require("web_search")`.

## API

| Function | Purpose |
| --- | --- |
| `web_search.search({query=..., max_response_bytes?})` | Return up to five `{title, url, description}` results, or `nil, {code, message}`. |

## Search details

`require("web_search").search({query="ESP-IDF HTTP client", max_response_bytes=65536})`
queries the configured Brave, Tavily or Bocha provider. The provider and key are selected at
boot. Lua cannot read the key or switch to another provider. Requests do not follow redirects
or automatically retry.

`query` must contain 1..1024 bytes without NUL. `max_response_bytes` defaults to 64 KiB and
accepts 1..262144 bytes; exceeding this bound fails instead of returning truncated data.

Returns an array of up to five `{title, url, description}` tables, preserving full field strings
inside the response/allocation limits. No results returns an empty JSON array. Operational
errors return `nil, {code, message}`, including `not_configured`, `provider_error`,
`invalid_response`, and HTTP transport/size errors. Invalid arguments raise a Lua error.

```lua
local results, err = require("web_search").search({query="ESP32 Lua documentation"})
if not results then return nil, err end
return results
```

Search blocks the current job for at most 15 seconds or its inherited deadline, subject to the
HTTP transport's cancellation behavior. Each call owns its buffers; concurrent searches share
only immutable provider configuration. Response buffers and decoded values consume the job's
shared Lua allocation budget. Large final values use the runtime's result reference mechanism.

The host can update provider credentials at runtime. New searches use the replacement snapshot; in-flight calls keep their original provider and key. Only the selected key is retained by the active module.
