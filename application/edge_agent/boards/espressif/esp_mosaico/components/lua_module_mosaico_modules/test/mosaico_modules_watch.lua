local modules = require("mosaico_modules")

local watcher, err = modules.watch({initial = true})
assert(watcher, err and err.message)

local left, left_err = watcher:next(1000)
assert(left, left_err and left_err.message)
local right, right_err = watcher:next(1000)
assert(right, right_err and right_err.message)
assert(left.initial and right.initial)
assert(left.slot ~= right.slot)
assert(watcher:close())

return {left, right}
