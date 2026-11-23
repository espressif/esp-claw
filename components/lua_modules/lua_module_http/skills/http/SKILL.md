---
{
  "name": "http",
  "description": "Fetch allowlisted HTTP APIs and stream large downloads into DATA storage."
}
---

# HTTP Request

Use `lua_exec` with `require("http")`. Discover module documentation with
`require("runtime").modules()` and read its `documentation` path through `storage.read_file`.

Use a unique `output_path` under `storage.get_root_dir()` for large or binary
downloads. Create any parent directory with `storage.mkdir`. Use `storage`
for local files. The device Lua VM does not expose `io`.

Estimate the total download time from the file size and throughput. For a slow
file, set the HTTP `timeout_ms` and give the enclosing `lua_exec` or `lua_run`
a longer deadline. Use `io_timeout_ms` to bound stalled network operations.

If the request returns `nil, err`, return both values. Use `err.code` and
`err.message` to distinguish policy, size and transport failures. Increasing
`max_bytes` only helps when the response body exceeds its limit. Check
`status == 200` and `bytes > 0` before using a full downloaded file.

Before launching a generated Lua file with `lua_run`, compile-check it with
`require("runtime").check({path = path})` and verify that the returned table has
`ok = true`. Read the relevant module documentation for method names.
