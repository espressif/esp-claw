local http = require("http")
local storage = require("storage")

local root = storage.get_root_dir()

local function read_all(path)
    local file <close> = assert(io.open(path, "rb"))
    return file:read("a")
end

local function request(path, opts)
    opts = opts or {}
    opts.url = "https://allowed.test/" .. path
    return http.request(opts)
end

local r = assert(request("ok"))
assert(r.body == "a\0b" and r.bytes == 3 and r.status == 200)
assert(#r.headers == 2 and r.headers[1].name == "Set-Cookie" and r.headers[2].value == "second")
assert(request("empty").body == "")
assert(request("echo", { method = "POST", body = "hello\0world" }).body == "hello\0world")
assert(request("404").status == 404)

r = assert(request("large", { max_bytes = 70000 }))
assert(#r.body == 70000)
r = nil

local _, err = request("large")
assert(err.code == "response_too_large" and err.message:find("body"))
_, err = request("headers-large")
assert(err.code == "response_too_large" and err.message:find("headers"))
_, err = request("transport")
assert(err.code == "transport_error")
_, err = request("timeout", { timeout_ms = 100 })
assert(err.code == "timeout")

local ok, invalid = pcall(request, "ok", { timeout_ms = 120001 })
assert(not ok and invalid:find("timeout_ms"))
ok, invalid = pcall(request, "ok", { io_timeout_ms = 120001 })
assert(not ok and invalid:find("io_timeout_ms"))

local job_path = storage.join_path(root, "job-deadline.bin")
assert(request("job-deadline", { output_path = job_path, timeout_ms = 2147483647 }).bytes == 3)
assert(os.remove(job_path))
ok, invalid = pcall(request, "ok", { output_path = job_path, timeout_ms = 2147483648 })
assert(not ok and invalid:find("timeout_ms"))

assert(request("redirect/relative").body == "a\0b")
assert(request("redirect/post", { method = "POST", body = "hello" }).body == "a\0b")
assert(request("redirect/cross").body == "a\0b")
_, err = request("redirect/cross", { headers = { Authorization = "secret" } })
assert(err.code == "redirect_denied")
_, err = request("redirect/denied")
assert(err.code == "redirect_denied")
_, err = request("redirect/downgrade")
assert(err.code == "redirect_denied")
_, err = request("redirect/loop")
assert(err.code == "redirect_limit")

assert(not pcall(request, "ok", { headers = { Host = "evil.test" } }))
assert(not pcall(request, "ok", { headers = { ["x"] = "a\r\nb" } }))

local download_path = storage.join_path(root, "download.bin")
assert(request("large", { output_path = download_path, max_bytes = 100000 }).bytes == 70000)
assert(#read_all(download_path) == 70000)
_, err = request("large", { output_path = download_path, max_bytes = 100 })
assert(err.code == "response_too_large")
assert(#read_all(download_path) == 70000)
for _, entry in ipairs(storage.listdir(root)) do
    assert(not entry.name:match("%.part$"))
end

return true
