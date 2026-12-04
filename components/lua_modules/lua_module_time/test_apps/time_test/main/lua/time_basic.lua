local time = require("time")

local start = time.millis()
time.sleep_ms(20)
-- A FreeRTOS delay of N ticks starts mid-tick, so it may return up to one 1 ms tick early.
assert(time.elapsed_ms(start) >= 19)
time.sleep_us(100)

local ticker = time.periodic(10)
for _ = 1, 3 do
    assert(type(ticker:wait()) == "boolean")
end
ticker:reset()
assert(type(ticker:wait()) == "boolean")

local ok = pcall(time.periodic, 0)
assert(not ok)
ok = pcall(time.sleep_us, 1000001)
assert(not ok)

local clock = time.clock()
assert(type(clock.valid) == "boolean")
assert(clock.sync == nil or type(clock.sync.state) == "string")
assert((clock.sync ~= nil) == (time.sync ~= nil))
print("time PASS", clock.valid and os.date("%Y-%m-%d %H:%M:%S") or "clock not set")
