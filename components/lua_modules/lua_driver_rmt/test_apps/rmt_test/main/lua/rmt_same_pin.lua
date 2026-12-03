local rmt = require("rmt")
local pin, timeout = assert(args.pin), args.timeout_ms
local tolerance = args.tolerance_ticks

assert(not pcall(rmt.tx, {}), "gpio is required")
assert(not pcall(rmt.tx, { gpio = args.unregistered_pin }), "unregistered GPIO must fail")
assert(not pcall(rmt.rx, { gpio = pin, resolution_hz = 0 }), "resolution must be positive")

local symbols = {
    { level0 = 1, duration0 = 1000, level1 = 0, duration1 = 1000 },
    { level0 = 1, duration0 = 500, level1 = 0, duration1 = 1500 },
    { level0 = 1, duration0 = 1500, level1 = 0, duration1 = 500 },
}

-- The shared GPIO lets RX sample TX's output through the GPIO matrix.
local rx = rmt.rx({ gpio = pin })
local tx = rmt.tx({ gpio = pin })
assert(tx:info().mode == "tx" and rx:info().mode == "rx")
assert(tx:info().gpio == pin and rx:info().resolution_hz == 1000000)

local function near(actual, wanted)
    return math.abs(actual - wanted) <= tolerance
end

rx:start()
tx:send(symbols, timeout)
local got = assert(rx:read(timeout))
assert(#got >= #symbols, "received " .. #got .. " symbols")
for i, want in ipairs(symbols) do
    local s = got[i]
    assert(s.level0 == 1 and near(s.duration0, want.duration0), string.format("symbol %d high: %d", i, s.duration0))
    -- RX ends on idle, so the final low phase is truncated.
    if i < #symbols then
        assert(s.level1 == 0 and near(s.duration1, want.duration1), string.format("symbol %d low: %d", i, s.duration1))
    end
end

tx:close()
tx:close()
rx:close()
assert(not pcall(tx.send, tx, symbols), "closed handle must raise")
return true
