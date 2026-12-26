-- Even status queries can wait for a remote Wi-Fi driver during a scan.
local wifi = require("wifi")
local req = args or {}

if req.action == "status" then
    local status, err = wifi.status()
    return { ok = status ~= nil, action = "status", sta = status and status.sta, err = err }
elseif req.action == "scan" then
    local list, err = wifi.scan({ limit = req.limit or 20 })
    if not list then
        return { ok = false, action = "scan", err = err }
    end
    return { ok = true, action = "scan", networks = list }
elseif req.action == "connect" then
    local res, err = wifi.connect(req.ssid, req.password or "", { timeout_ms = req.timeout_ms or 35000 })
    if not res then
        return { ok = false, action = "connect", ssid = req.ssid, err = err }
    end
    return { ok = true, action = "connect", ssid = res.ssid, ip = res.ip }
end

return { ok = false, action = tostring(req.action), err = { code = "invalid_arg", message = "unknown wifi worker action" } }
