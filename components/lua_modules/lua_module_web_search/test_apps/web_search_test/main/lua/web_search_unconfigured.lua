local web_search = require("web_search")

assert(not pcall(web_search.search, {}), "query is required")
assert(not pcall(web_search.search, { query = "" }), "empty query raises")
assert(not pcall(web_search.search, { query = string.rep("q", 1025) }), "query above 1024 bytes raises")
assert(not pcall(web_search.search, { query = "a\0b" }), "NUL in query raises")
assert(not pcall(web_search.search, { query = "esp", max_response_bytes = 0 }), "max_response_bytes below 1 raises")
assert(not pcall(web_search.search, { query = "esp", max_response_bytes = 262145 }), "max_response_bytes above 256 KiB raises")

-- An empty API key leaves the provider unconfigured; no request is sent.
local results, err = web_search.search({ query = "esp" })
assert(results == nil and err and err.code == "not_configured", "unconfigured search must report not_configured")
return true
