local rmt = require("rmt")
local wait = require("wait")
local pin, timeout = assert(args.pin), args.timeout_ms
local tolerance = args.tolerance_ticks

assert(not pcall(rmt.tx, {}), "gpio is required")
assert(not pcall(rmt.tx, { gpio = args.unregistered_pin }), "unregistered GPIO must fail")
assert(not pcall(rmt.tx, { gpio = pin, unknown = 1 }), "unknown tx opt must fail")
assert(not pcall(rmt.rx, { gpio = pin, resolution_hz = 0 }), "resolution must be positive")

local symbols = {
    { level0 = 1, duration0 = 1000, level1 = 0, duration1 = 1000 },
    { level0 = 1, duration0 = 500, level1 = 0, duration1 = 1500 },
    { level0 = 1, duration0 = 1500, level1 = 0, duration1 = 500 },
}

local function near(actual, wanted)
    return math.abs(actual - wanted) <= tolerance
end

-- The shared GPIO lets RX sample TX's output through the GPIO matrix.
do
    local rx <close> = rmt.rx({ gpio = pin })
    local tx <close> = rmt.tx({ gpio = pin })
    assert(tx:info().mode == "tx" and rx:info().mode == "rx")
    assert(tx:info().gpio == pin and rx:info().resolution_hz == 1000000)

    -- Timeout must reset the RX FSM cleanly for subsequent receives.
    local timed_out, err = rx:receive(40)
    assert(timed_out == nil and err == "timeout", "expected timeout on idle pin")

    rx:start()
    tx:send(symbols, timeout)
    assert(wait.any({ rx }, timeout)[rx])
    local got = assert(rx:read(0))
    assert(#got >= #symbols, "received " .. #got .. " symbols")
    for i, want in ipairs(symbols) do
        local s = got[i]
        assert(s.level0 == 1 and near(s.duration0, want.duration0), string.format("symbol %d high: %d", i, s.duration0))
        -- RX ends on idle, so the final low phase is truncated.
        if i < #symbols then
            assert(s.level1 == 0 and near(s.duration1, want.duration1), string.format("symbol %d low: %d", i, s.duration1))
        end
    end

    -- Binary raw symbol packing (zero Lua symbol tables).
    local packed = table.concat({
        string.pack("<I4", 800 | (1 << 15) | (800 << 16) | (0 << 31)),
        string.pack("<I4", 400 | (1 << 15) | (1200 << 16) | (0 << 31)),
    })
    rx:start()
    tx:send_raw(packed, timeout)
    local raw_rx = assert(rx:read_raw(timeout))
    assert(#raw_rx >= 8 and (#raw_rx % 4) == 0, "expected 4-byte packed symbols")

    rx:start()
    rx:stop()

    tx:close()
    tx:close()
    assert(not pcall(tx.send, tx, symbols), "closed handle must raise")
end
return true
