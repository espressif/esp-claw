-- Collect a device health summary: chip, firmware, reset reason, memory pools and CPU load.
local system = require("system")

local info = system.info()
local summary = {
    chip = string.format("%s rev %d, %d cores", info.chip.model, info.chip.revision, info.chip.cores),
    features = table.concat(info.chip.features, ","),
    firmware = string.format("%s %s, IDF %s", info.firmware.app_name, info.firmware.version, info.firmware.idf),
    reset_reason = info.reset_reason,
    uptime_s = info.uptime_s,
    memory = {},
}

for name, pool in pairs(system.memory()) do
    summary.memory[name] = {free = pool.free, min_free = pool.min_free, largest_block = pool.largest_block}
end

-- Task and CPU statistics depend on FreeRTOS trace options and may be absent.
if system.tasks then
    summary.task_count = #system.tasks()
end
if system.cpu then
    local cpu = assert(system.cpu({window_ms = 200}))
    summary.cpu_percent = cpu.usage_percent
end

return summary
