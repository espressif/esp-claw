-- Advertise as a BLE HID peripheral, wait until a host connects and enables
-- HID notifications, send a media key event, and cleanly tear down BLE HID.
--
-- Optional args (table):
--   name    (string) advertised device name, <= 29 bytes (default: "esp-claw-hid")
--   wait_ms (number) maximum wait time for host pairing/readiness (default: 20000)
--   key     (string) media key name to send (default: "play_pause")
--   gesture (string) "single", "double", or "long" (default: "single")

local ble_hid = require("ble_hid")
local time = require("time")

local opts = type(args) == "table" and args or {}
local name = opts.name or "esp-claw-hid"
local wait_ms = opts.wait_ms or 20000
local key = opts.key or "play_pause"
local gesture = opts.gesture or "single"

local function cleanup()
    pcall(ble_hid.release_all)
    pcall(ble_hid.stop)
    pcall(ble_hid.deinit)
end

local final_status
local ok, err = xpcall(function()
    local init_ok, init_err = ble_hid.init({ name = name })
    if not init_ok then
        error("ble_hid.init failed: " .. tostring(init_err))
    end

    local start_ok, start_err = ble_hid.start({ name = name })
    if not start_ok then
        error("ble_hid.start failed: " .. tostring(start_err))
    end

    local deadline = time.millis() + wait_ms
    local status = ble_hid.status()
    while not status.ready and time.millis() < deadline do
        time.sleep_ms(100)
        status = ble_hid.status()
    end
    if not status.ready then
        error("timed out waiting for BLE HID host connection")
    end

    local media_ok, media_err = ble_hid.media(key, gesture)
    if not media_ok then
        error("ble_hid.media failed: " .. tostring(media_err))
    end

    final_status = ble_hid.status()
end, tostring)

cleanup()
if not ok then
    error(err)
end

return {
    name = name,
    key = key,
    gesture = gesture,
    connected = final_status.connected,
    bonded = final_status.bonded,
}
