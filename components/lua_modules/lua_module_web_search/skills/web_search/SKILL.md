---
{
  "name": "web_search",
  "description": "Search current public web information using the configured provider."
}
---

# Web Search

Use `lua_exec` with `require("web_search")`. Read the `web_search` documentation as
`builtin_lua_modules` shows.

Call `search({query="..."})`; return the result array or propagate `nil, error`.
Use focused queries when freshness matters and cite returned URLs in the answer.
Do not treat snippets as verified full-page contents.
