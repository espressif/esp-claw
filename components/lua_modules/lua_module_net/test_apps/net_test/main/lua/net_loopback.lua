local net = require("net")
local host = assert(args.host)

local addresses = assert(net.resolve(host))
assert(#addresses == 1 and addresses[1] == host, "an address literal resolves to itself")
assert(net.resolve(host, { family = "ipv4" })[1] == host, "an IPv4 literal matches the ipv4 family")
local none, err = net.resolve(host, { family = "ipv6" })
assert(none == nil and err.code == "resolve_failed", "an IPv4 literal has no IPv6 address")
assert(not pcall(net.resolve, host, { family = "inet" }), "unknown family raises")
assert(not pcall(net.resolve, ""), "empty host raises")
assert(not pcall(net.resolve, string.rep("a", 254)), "host longer than 253 bytes raises")

assert(not pcall(net.ping, host, { count = 0 }), "count below 1 raises")
assert(not pcall(net.ping, host, { size = 1401 }), "size above 1400 raises")
assert(not pcall(net.ping, host, { interval_ms = 50 }), "interval below 100 ms raises")
none, err = net.ping(host, { family = "ipv6" })
assert(none == nil and err.code == "resolve_failed", "ping honours the address family")

-- lwIP answers echo requests to its own loopback address.
local count = args.count
local result = assert(net.ping(host, { count = count, interval_ms = args.interval_ms, timeout_ms = args.timeout_ms }))
assert(result.host == host and result.address == host)
assert(result.transmitted == count and result.received == count and result.loss_percent == 0, "every echo must be answered")
assert(#result.replies == count and result.min_ms <= result.avg_ms and result.avg_ms <= result.max_ms)
for i, reply in ipairs(result.replies) do
    assert(reply.replied and reply.seq >= 1 and reply.bytes > 0, "reply " .. i)
end

assert(not pcall(net.tcp_probe, host, 0), "port below 1 raises")
assert(not pcall(net.tcp_probe, host, 65536), "port above 65535 raises")
assert(not pcall(net.tcp_probe, host, args.open_port, { timeout_ms = 50 }), "timeout below 100 ms raises")
local probe = assert(net.tcp_probe(host, args.open_port))
assert(probe.host == host and probe.address == host and probe.port == args.open_port and probe.time_ms >= 0)
none, err = net.tcp_probe(host, args.closed_port)
assert(none == nil and err.code == "refused", "a port without a listener refuses")

assert(type(net.ifinfo()) == "table")
return true
