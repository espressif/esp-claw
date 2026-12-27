---
{
  "name": "ble",
  "description": "Operate ESP-Claw BLE: initialize BLE, advertise, handle connections, process events, and inspect module state."
}
---

# BLE

Use this skill for ordinary BLE advertising and GATT Server tasks. Use `ble_hid` only when the user explicitly asks for HID keyboard, mouse, or media control; never as a fallback for ordinary BLE failures. Both modules share one controller and must not advertise at the same time, so stop one before starting the other.

## Start Advertising

`start_ble.lua` initializes BLE, defines a demo GATT service `fff0` with characteristic `fff1` (`rx_tx`), advertises as `esp-claw`, and loops on BLE events. Start it in the background:

```json
{"path":"{CUR_SKILL_DIR}/scripts/start_ble.lua","name":"ble","exclusive":"ble","timeout_ms":0}
```

## Stop

Cancel the job with `lua_jobs` `{"action":"stop","name":"ble","wait_ms":5000}`, then release the stack:

```json
{"path":"{CUR_SKILL_DIR}/scripts/stop_ble.lua","args":{},"timeout_ms":10000}
```

## Custom Profiles

For another device name, GATT profile, security setting, notify, or indicate, read the `ble` documentation as `builtin_lua_modules` shows and write a script with `lua_package_authoring`. Event callbacks run only while the script calls `ble.process_events(...)`, so run it with `lua_run`.
