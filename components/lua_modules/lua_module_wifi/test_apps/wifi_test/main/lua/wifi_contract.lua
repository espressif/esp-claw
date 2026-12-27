local wifi = require("wifi")

-- The test firmware has no station network, so the station is idle alongside the open SoftAP.
local status = assert(wifi.status())
assert(status.mode == "apsta", status.mode)
assert(status.sta.configured == false and status.sta.connected == false and status.sta.ip == nil)
assert(status.ap.active and status.ap.ip == "192.168.4.1" and math.type(status.ap.clients) == "integer")
assert(status.ap.ssid:find("^esp%-claw%-"), status.ap.ssid)
assert(status.ap.password == nil and status.sta.password == nil, "passwords are never returned")

assert(not pcall(wifi.scan, { limit = 0 }), "limit below 1 raises")
assert(not pcall(wifi.scan, { limit = 33 }), "limit above 32 raises")
local networks = assert(wifi.scan({ limit = 8 }))
assert(#networks <= 8)
local seen = {}
for i, network in ipairs(networks) do
    assert(#network.ssid > 0 and not seen[network.ssid], "one entry per named network")
    assert(type(network.channel) == "number" and type(network.auth_mode) == "string")
    assert(i == 1 or networks[i - 1].rssi >= network.rssi, "strongest first")
    seen[network.ssid] = true
end

assert(not pcall(wifi.connect, ""), "empty ssid raises")
assert(not pcall(wifi.connect, string.rep("s", 33)), "ssid longer than 32 bytes raises")
assert(not pcall(wifi.connect, "home", "short"), "password shorter than 8 bytes raises")
assert(not pcall(wifi.connect, "home", string.rep("p", 64)), "password longer than 63 bytes raises")
assert(not pcall(wifi.connect, "home", nil, { timeout_ms = 10 }), "timeout below 1000 ms raises")

local function expect(code, ...)
    local result, err = wifi.connect(...)
    assert(result == nil and err.code == code, ("expected %s, got %s"):format(code, err and err.code))
    if code ~= "busy" and select(1, ...) ~= "pending" then
        assert(err.message:find("wifi.status()", 1, true), "connection errors must direct callers to live status")
    end
end
expect("not_found", "missing", "password")
expect("timeout", "no-ip", "password")
expect("busy", "busy", "password")
expect("timeout", "pending", nil, { timeout_ms = 1000 })
expect("auth_failed", "auth-fail", "secret123")

local w <close> = assert(wifi.watch())
assert(w:take() == false)
return true
