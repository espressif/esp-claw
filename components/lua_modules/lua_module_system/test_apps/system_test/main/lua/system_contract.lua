local system = require("system")

local info = system.info()
assert(type(info.chip.model) == "string" and info.chip.cores >= 1 and type(info.chip.features) == "table")
assert(type(info.firmware.version) == "string" and type(info.firmware.idf) == "string")
assert(type(info.firmware.app_name) == "string" and type(info.reset_reason) == "string" and info.uptime_s >= 0)

for name, pool in pairs(system.memory()) do
    assert(pool.total >= pool.free and pool.free >= pool.min_free and pool.free >= pool.largest_block, name)
end

if system.tasks then
    local tasks = system.tasks()
    assert(#tasks > 0 and type(tasks[1].name) == "string" and tasks[1].stack_free_bytes >= 0)
end

if system.cpu then
    local cpu = assert(system.cpu({ window_ms = 50 }))
    assert(cpu.window_ms == 50 and #cpu.cores == info.chip.cores and type(cpu.tasks) == "table")
    assert(not pcall(system.cpu, { window_ms = 0 }))
end

return { model = info.chip.model, tasks = system.tasks ~= nil, cpu = system.cpu ~= nil }
