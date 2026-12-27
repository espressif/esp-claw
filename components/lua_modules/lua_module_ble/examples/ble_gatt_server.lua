-- Run a BLE GATT peripheral that advertises service fff0, accepts characteristic
-- writes on fff1, and sends notifications back to subscribed peers.
--
-- Optional args (table):
--   name          (string) GAP advertised device name, <= 28 bytes (default: "esp-claw")
--   initial_value (string) initial value for the rx_tx characteristic (default: "hello")
--   duration_ms   (number) event loop duration before shutdown (default: 30000)

local ble = require("ble")
local time = require("time")

local opts = type(args) == "table" and args or {}
local name = opts.name or "esp-claw"
local initial_value = opts.initial_value or "hello"
local duration_ms = opts.duration_ms or 30000

local subscribed = {}
local writes = 0
local connected_peers = 0

local function cleanup()
    pcall(ble.adv_stop)
    pcall(ble.on_event, nil)
    pcall(ble.deinit)
end

local ok, err = xpcall(function()
    local init_ok, init_err = ble.init()
    if not init_ok then
        error("ble.init failed: " .. tostring(init_err))
    end

    local name_ok, name_err = ble.set_name(name)
    if not name_ok then
        error("ble.set_name failed: " .. tostring(name_err))
    end

    local gatt_ok, gatt_err = ble.gatts_define({
        services = {
            {
                uuid = "fff0",
                characteristics = {
                    {
                        uuid = "fff1",
                        id = "rx_tx",
                        properties = { read = true, write = true, notify = true },
                        permissions = { read = true, write = true },
                        value = initial_value,
                        max_len = 128,
                    },
                },
            },
        },
    })
    if not gatt_ok then
        error("ble.gatts_define failed: " .. tostring(gatt_err))
    end

    local cb_ok, cb_err = ble.on_event(function(ev)
        if ev.type == "connected" then
            connected_peers = connected_peers + 1
        elseif ev.type == "disconnected" then
            subscribed[ev.conn_index] = nil
        elseif ev.type == "subscribe_changed" and ev.characteristic_id == "rx_tx" then
            subscribed[ev.conn_index] = ev.notify or ev.indicate
        elseif ev.type == "gatts_write" and ev.characteristic_id == "rx_tx" then
            writes = writes + 1
            ble.gatts_set_value({ characteristic_id = "rx_tx", data = ev.data })
            if subscribed[ev.conn_index] then
                ble.notify({
                    conn_index = ev.conn_index,
                    characteristic = "rx_tx",
                    data = "echo:" .. tostring(ev.data),
                })
            end
        end
    end)
    if not cb_ok then
        error("ble.on_event failed: " .. tostring(cb_err))
    end

    local adv_ok, adv_err = ble.adv_start({
        data = { name = name, service_uuids = { "fff0" } },
    })
    if not adv_ok then
        error("ble.adv_start failed: " .. tostring(adv_err))
    end

    local deadline = time.millis() + duration_ms
    while time.millis() < deadline do
        ble.process_events(100)
    end
end, tostring)

cleanup()
if not ok then
    error(err)
end

return {
    name = name,
    connected_peers = connected_peers,
    writes = writes,
}
