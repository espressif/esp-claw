-- Diagnose IP connectivity step by step: interface addresses, gateway, DNS and a target service.
-- args: host (default "example.com"), port (TCP port on host, default 443), count (pings per target, default 3).
-- Each step records its own outcome, so an early failure does not hide the later ones.
-- The TCP handshake decides reachability because many networks drop ICMP; the ping adds latency.
-- For the Wi-Fi link itself, see wifi.status().
local net = require("net")

local a = type(args) == "table" and args or {}
local host = a.host or "example.com"
local port = a.port or 443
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
    local probe, probe_err = net.tcp_probe(host, port)
    report.service = probe and {ok = true, address = probe.address, port = port, time_ms = probe.time_ms} or {ok = false, port = port, error = probe_err}
    report.ping = ping_summary(host)
end
return report
