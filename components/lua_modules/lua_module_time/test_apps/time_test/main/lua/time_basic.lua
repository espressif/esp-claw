local time = require("time")
local wait = require("wait")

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

-- Test one-shot timer wait and reset.
local timer_start = time.millis()
local one_shot = time.timer(15)
assert(one_shot:wait() == true)
assert(time.elapsed_ms(timer_start) >= 14)
assert(one_shot:wait() == false)
one_shot:reset(10)
assert(one_shot:wait() == true)

-- Test timers as wait.any sources: earlier deadline must win without waiting for the slower one.
local slow = time.timer(400)
local fast = time.timer(15)
local any_start = time.millis()
local ready = wait.any({ slow, fast }, 500)
assert(ready[fast] == true and not ready[slow])
assert(time.elapsed_ms(any_start) < 200)

-- Test periodic ticker as a wait.any source.
local periodic_src = time.periodic(15)
local p_ready = wait.any({ periodic_src }, 200)
assert(p_ready[periodic_src] == true)
assert(periodic_src:wait() == false)

local ok = pcall(time.periodic, 0)
assert(not ok)
ok = pcall(time.timer, -1)
assert(not ok)
ok = pcall(time.sleep_us, 1000001)
assert(not ok)

local clock = time.clock()
assert(type(clock.valid) == "boolean")
assert(clock.sync == nil or type(clock.sync.state) == "string")
assert((clock.sync ~= nil) == (time.sync ~= nil))
print("time PASS", clock.valid and os.date("%Y-%m-%d %H:%M:%S") or "clock not set")
