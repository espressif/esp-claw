# Local image inspection

Inspect a local image with the configured model through `local llm_inspect = require("llm_inspect")`.

## API

| Function | Purpose |
| --- | --- |
| `llm_inspect.inspect_image({path=..., prompt=...})` | Return the image analysis string, or `nil, {code, message}`. |

## Image inspection details

`require("llm_inspect").inspect_image({path=absolute_path, prompt="Describe the scene"})`
returns the analysis string or `nil, {code,message}`. The path must be inside permitted
SYSTEM/DATA storage. JPG/JPEG, PNG, GIF and WebP are supported. The selected model must
accept local image input. Invalid arguments raise Lua errors; the prompt is limited to
16 KiB without NUL. Provider responses containing embedded NUL are rejected explicitly.

The module uses the host-configured independent image inference client, supporting
OpenAI compatible Chat Completions, Responses and Anthropic compatible endpoints.
Credentials are never exposed to Lua. Changing host configuration preserves the immutable
configuration of an in-flight request. An unconfigured client returns `not_configured`.

Image size follows the host profile (default 512 KiB). Native media encoding and provider
payload buffers have their own input and response limits, separate from the VM allocation
budget; only one request runs per module instance. Another request returns `busy`.
The native response bound is 128 KiB including its terminator. Text is never silently
truncated; the Lua runtime can deliver a large final result through a result reference.

The call blocks the current job, inherits its cancellation/deadline, and limits socket waits
to the remaining operation time. Cancellation may wait for a blocking DNS/TLS/socket call.
Redirects are disabled to prevent forwarding credentials. No automatic retry is performed.
All media, HTTP and result buffers are cleaned up on error and VM exit.

```lua
local storage = require("storage")
return require("llm_inspect").inspect_image({
  path=storage.join_path(storage.get_root_dir(), "inbox/photo.jpg"),
  prompt="Describe the main objects and any readable text."
})
```
