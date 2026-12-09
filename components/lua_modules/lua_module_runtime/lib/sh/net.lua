-- Network commands of the sh library.
local core = require("sh.core")
local command, fail, need, parse = core.command, core.fail, core.need, core.parse

local PING_MAX_COUNT = 20
local PING_MAX_SIZE = 1400
local PING_DEFAULT_SIZE = 56
local PING_MAX_SECONDS = 10

local function milliseconds(command_name, option, value, min_seconds, max_seconds)
    local seconds = tonumber(value)
    if not seconds or seconds < min_seconds or seconds > max_seconds then
        fail("%s: %s must be %s-%s seconds", command_name, option, min_seconds, max_seconds)
    end
    return math.floor(seconds * 1000 + 0.5)
end

command("ping", "ping [-c 1-20] [-i SECONDS] [-W SECONDS] [-s SIZE] HOST", function(_, args, _, out)
    local options, operands = parse("ping", args, nil, "ciWs")
    if #operands ~= 1 then
        fail("ping: expected one host")
    end
    local host = operands[1]
    local size = options.s and core.to_integer("ping", "-s", options.s, 0, PING_MAX_SIZE)
    local result, err = need("net", "ping").ping(host, {
        count = options.c and core.to_integer("ping", "-c", options.c, 1, PING_MAX_COUNT),
        interval_ms = options.i and milliseconds("ping", "-i", options.i, 0.1, PING_MAX_SECONDS),
        timeout_ms = options.W and milliseconds("ping", "-W", options.W, 0.1, PING_MAX_SECONDS),
        size = size,
    })
    if not result then
        fail("ping: %s", err and err.message or "failed")
    end
    out:line(string.format("PING %s (%s): %d data bytes", host, result.address, size or PING_DEFAULT_SIZE))
    for _, reply in ipairs(result.replies) do
        out:line(reply.replied and string.format("%d bytes from %s: icmp_seq=%d%s time=%d ms", reply.bytes, result.address,
            reply.seq, reply.ttl and " ttl=" .. reply.ttl or "", reply.time_ms) or "Request timeout for icmp_seq=" .. reply.seq)
    end
    out:line(string.format("--- %s ping statistics ---\n%d packets transmitted, %d received, %.0f%% packet loss, time %d ms", host,
        result.transmitted, result.received, result.loss_percent, result.time_ms))
    if result.min_ms then
        out:line(string.format("rtt min/avg/max = %d/%.1f/%d ms", result.min_ms, result.avg_ms, result.max_ms))
    end
end)

command("dns", "dns NAME...", function(_, args, _, out)
    local _, operands = parse("dns", args)
    if #operands == 0 then
        fail("dns: missing host name")
    end
    local net = need("net", "dns")
    for _, name in ipairs(operands) do
        local addresses, err = net.resolve(name)
        for _, address in ipairs(addresses or fail("dns: %s", err and err.message or "failed")) do
            out:line(name .. " has address " .. address)
        end
    end
end)

command("ifinfo", "ifinfo [KEY]", function(_, args, _, out)
    local _, operands = parse("ifinfo", args)
    for _, item in ipairs(need("net", "ifinfo").ifinfo()) do
        if not operands[1] or operands[1] == item.key then
            out:line(string.format("%s%s: %s%s", item.key, item.desc and " (" .. item.desc .. ")" or "", item.up and "up" or "down",
                item.default and ", default" or ""))
            if item.mac then
                out:line("  mac " .. item.mac .. (item.hostname and "  hostname " .. item.hostname or ""))
            end
            if item.ip then
                out:line(string.format("  inet %s  netmask %s  gateway %s", item.ip, item.netmask, item.gateway))
            end
            for _, address in ipairs(item.ipv6 or {}) do
                out:line("  inet6 " .. address)
            end
            if #item.dns > 0 then
                out:line("  dns " .. table.concat(item.dns, " "))
            end
        end
    end
end)
