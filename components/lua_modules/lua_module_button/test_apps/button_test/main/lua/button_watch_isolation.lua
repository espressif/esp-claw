local button = require("button")
local time = require("time")
local wait = require("wait")

local a <close> = assert(button.open({ type = "mock", name = "key_a", short_press_ms = 60 }))
local b <close> = assert(button.open({ type = "mock", name = "key_b", short_press_ms = 60 }))

local wa <close> = assert(a:watch({ events = { "single_click" } }))
local wb <close> = assert(b:watch({ events = { "single_click" } }))
local w_all <close> = assert(button.watch({ buttons = { a, b }, events = { "single_click" } }))

-- Trigger only key_b; wa must remain unready while wb and w_all wake.
assert(b:set_level(true))
time.sleep_ms(25)
assert(b:set_level(false))
time.sleep_ms(90)

local ready = wait.any({ wa, wb }, 500)
assert(ready[wb] == true and not ready[wa], "wa suffered spurious wakeup from key_b")

local ev_b = assert(wb:next(0))
assert(ev_b.id == "key_b" and ev_b.event == "single_click")

local _, err_a = wa:next(0)
assert(err_a and err_a.code == "timeout")

local ev_all = assert(w_all:next(100))
assert(ev_all.id == "key_b" and ev_all.event == "single_click")

print("button_watch_isolation PASS")
