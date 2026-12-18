local button = require("button")

-- 1) Invalid config arguments raise Lua errors
assert(not pcall(button.open, "bad"))
assert(not pcall(button.open, {}))
assert(not pcall(button.open, { type = "mock", unknown_field = 1 }))
assert(not pcall(button.open, { device = "x", type = "mock" }))
assert(not pcall(button.open, { type = "gpio", gpio = 4, active_level = 2 }))
assert(not pcall(button.open, { type = "mock", short_press_ms = 200, long_press_ms = 100 }))

-- 2) Operational errors return nil, { code, message }
local missing, err_missing = button.get("nonexistent_board_button")
assert(missing == nil and err_missing.code == "not_found")

local b_missing, b_err = button.open({ device = "nonexistent_board_button" })
assert(b_missing == nil and b_err.code == "not_found")

-- 3) Scope <close> and explicit close cleanup
do
    local tmp <close> = assert(button.open({ type = "mock", name = "scoped_key" }))
    local list = button.list()
    assert(#list == 1 and list[1].id == "scoped_key")
    local w <close> = assert(tmp:watch())
    local ev, t_err = w:next(10)
    assert(ev == nil and t_err.code == "timeout")
end
assert(#button.list() == 0, "scoped <close> did not release button")

-- 4) Closed handle rejects operations cleanly
local btn = assert(button.open({ type = "mock", name = "closed_key" }))
local w = assert(btn:watch())
assert(w:close() == true)
assert(w:close() == true) -- idempotent
local _, w_err = w:next(0)
assert(w_err and w_err.code == "closed")

assert(btn:close() == true)
assert(btn:close() == true) -- idempotent
assert(not pcall(btn.is_pressed, btn))
assert(not pcall(btn.info, btn))
assert(#button.list() == 0)

print("button_errors_lifecycle PASS")
