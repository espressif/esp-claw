-- Diagnose IP connectivity step by step: interface addresses, gateway, DNS and a target host.
-- args: host (default "example.com"), count (pings per target, default 3).
-- Each step records its own outcome, so an early failure does not hide the later ones.
-- For the Wi-Fi link itself, see wifi.status().
local net = require("net")

local a = type(args) == "table" and args or {}
local host = a.host or "example.com"
local ping_options = {count = a.count or 3, interval_ms = 200, timeout_ms = 1000}

local function ping_summary(target)
    local result, err = net.ping(target, ping_options)
    if not result then
        return {ok = false, error = err}
    end
    return {ok = result.received > 0, address = result.address, loss_percent = result.loss_percent, avg_ms = result.avg_ms}
end

local report = {interfaces = {}}
for _, info in ipairs(net.ifinfo()) do
    report.interfaces[#report.interfaces + 1] = {key = info.key, up = info.up, ip = info.ip, gateway = info.gateway}
    if info.default and info.gateway then
        report.gateway = ping_summary(info.gateway)
    end
end

local addresses, err = net.resolve(host)
report.dns = addresses and {ok = true, addresses = addresses} or {ok = false, error = err}
if addresses then
    report.target = ping_summary(host)
end
return report
