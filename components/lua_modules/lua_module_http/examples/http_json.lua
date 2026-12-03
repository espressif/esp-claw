-- Call a JSON HTTP API and decode the reply.
-- args: url (required), method (default "GET"), body (table sent as JSON), timeout_ms (default 10000).
-- The host must be in the device's HTTP allowlist; Lua cannot extend it.
local http, json = require("http"), require("json")

local a = type(args) == "table" and args or {}
local url = assert(a.url, "args.url is required")

local request = {
    url = url,
    method = a.method or "GET",
    timeout_ms = a.timeout_ms or 10000,
    max_bytes = 32768,
    headers = {Accept = "application/json"},
}
if a.body ~= nil then
    request.body = json.encode(a.body)
    request.headers["Content-Type"] = "application/json"
end

local response, err = http.request(request)
if not response then
    -- Keep the structured error (host_denied, timeout, transport_error, ...) for the caller.
    return nil, err
end
if response.status < 200 or response.status >= 300 then
    return nil, {code = "http_status", message = string.format("HTTP %d: %s", response.status, response.body:sub(1, 200))}
end

local ok, data = pcall(json.decode, response.body)
if not ok then
    return nil, {code = "invalid_json", message = tostring(data)}
end
return {status = response.status, data = data}
