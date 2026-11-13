---
{
  "name": "http",
  "description": "Fetch allowlisted HTTP APIs and stream large downloads into DATA storage."
}
---

# HTTP Request

Use `lua_exec` with `require("http")`. Discover module documentation with
`require("runtime").modules()` and read its `documentation` path through `storage.read_file`.

Call `request({url="..."})` and check `status` before interpreting the body.
Use a unique DATA `output_path` for large or binary downloads. Handle size errors explicitly.
