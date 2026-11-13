---
{
  "name": "web_search",
  "description": "Search current public web information using the configured provider."
}
---

# Web Search

Use `lua_exec` with `require("web_search")`. Discover module documentation with
`require("runtime").modules()` and read its `documentation` path through `storage.read_file`.

Call `search({query="..."})`; return the result array or propagate `nil, error`.
Use focused queries when freshness matters and cite returned URLs in the answer.
Do not treat snippets as verified full-page contents.
