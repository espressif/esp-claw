local net = require("net")
local host = assert(args.host)

local addresses = assert(net.resolve(host))
assert(#addresses == 1 and addresses[1] == host, "an address literal resolves to itself")
assert(not pcall(net.resolve, ""), "empty host raises")
assert(not pcall(net.resolve, string.rep("a", 254)), "host longer than 253 bytes raises")

assert(not pcall(net.ping, host, { count = 0 }), "count below 1 raises")
assert(not pcall(net.ping, host, { size = 1401 }), "size above 1400 raises")
assert(not pcall(net.ping, host, { interval_ms = 50 }), "interval below 100 ms raises")

-- lwIP answers echo requests to its own loopback address.
local count = args.count
local result = assert(net.ping(host, { count = count, interval_ms = args.interval_ms, timeout_ms = args.timeout_ms }))
assert(result.host == host and result.address == host)
assert(result.transmitted == count and result.received == count and result.loss_percent == 0, "every echo must be answered")
assert(#result.replies == count and result.min_ms <= result.avg_ms and result.avg_ms <= result.max_ms)
for i, reply in ipairs(result.replies) do
    assert(reply.replied and reply.seq >= 1 and reply.bytes > 0, "reply " .. i)
end

assert(type(net.ifinfo()) == "table")
assert(net.wifi().connected == false, "no station link without Wi-Fi")
return true
