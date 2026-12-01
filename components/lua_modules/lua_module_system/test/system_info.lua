local system = require("system")

local function print_kv(key, value)
    print(string.format("[system_demo] %s: %s", tostring(key), tostring(value)))
end

print("[system_demo] start")

local info = system.info()
local chip = info.chip
print_kv("chip", string.format("%s rev %d, %d cores, %s", chip.model, chip.revision, chip.cores, table.concat(chip.features, ",")))
print_kv("firmware", string.format("%s (%s), IDF %s", info.firmware.version, info.firmware.git, info.firmware.idf))
print_kv("reset_reason", info.reset_reason)
print_kv("uptime_s", info.uptime_s)

for name, pool in pairs(system.memory()) do
    print_kv(name, string.format("free=%d total=%d min_free=%d largest=%d", pool.free, pool.total, pool.min_free, pool.largest_block))
end

if system.tasks then
    print_kv("tasks", #system.tasks())
end

if system.cpu then
    local cpu = assert(system.cpu({ window_ms = 200 }))
    print_kv("cpu_percent", string.format("%.1f", cpu.usage_percent))
end

for _, netif in ipairs(system.netifs()) do
    print_kv(netif.key, netif.ipv4 and netif.ipv4.address or "no address")
end

local wifi = system.wifi()
if wifi.connected then
    print_kv("wifi", string.format("%s rssi=%d", wifi.ssid, wifi.rssi))
else
    print("[system_demo] wifi: not connected")
end

print("[system_demo] done")
