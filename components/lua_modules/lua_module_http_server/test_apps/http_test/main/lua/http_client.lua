local http, json, time = require("http"), require("json"), require("time")
local base = assert(args.base)
local api = base .. "/api/lua/" .. args.app
local page_url = base .. "/lua/" .. args.app .. "/" .. args.page_name

-- The server job registers its routes asynchronously; unknown apps answer 404 until then.
local res
for _ = 1, args.polls do
    res = http.request({ url = api .. "/state?x=1", timeout_ms = args.timeout_ms })
    if res and res.status == 200 then
        break
    end
    time.sleep_ms(args.poll_ms)
end
assert(res and res.status == 200, "server app never became ready")
local state = json.decode(res.body)
assert(state.ok == true and state.method == "GET" and state.path == "/state" and state.x == "1", res.body)

res = assert(http.request({ url = api .. "/echo", method = "POST", body = "ping", headers = { ["Content-Type"] = "text/plain" } }))
assert(res.status == 201 and res.body == "ping", "POST echo")
res = assert(http.request({ url = api .. "/empty" }))
assert(res.status == 204 and res.body == "", "nil callback result is 204")
res = assert(http.request({ url = api .. "/missing" }))
assert(res.status == 404, "unknown route is 404")

res = assert(http.request({ url = page_url }))
assert(res.status == 200 and res.body == args.page, "static file")
local _, err = http.request({ url = page_url, max_bytes = 4 })
assert(err and err.code == "response_too_large", "max_bytes must bound the body")

_, err = http.request({ url = "http://example.com/" })
assert(err and err.code == "host_denied", "hosts outside the allowlist are denied")
assert(not pcall(http.request, {}), "url is required")
assert(not pcall(http.request, { url = api, method = "BREW" }), "unknown method raises")
return true
