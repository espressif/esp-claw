# Lua Wi-Fi

Station and SoftAP status, nearby network scans and station switching through `local wifi = require("wifi")`. Use `net` for DNS, ping and interface addresses.

## Conventions

- Invalid arguments raise Lua errors. Operational failures return `nil, {code, message}`.
- Passwords are write-only: no function returns the station or SoftAP password.
- `wifi.connect` is present only when the firmware wires persistent Wi-Fi settings.

## API

### `wifi.status()`
Returns `{mode, sta, ap}` without blocking:

- `mode`: `"off"`, `"apsta"` (the station is idle until configured) or `"sta_only"`.
- `sta`: `{configured, connected, ssid?, ip?, bssid?, rssi?, channel?, auth_mode?, last_error?, last_reason?}`. `ssid` is the connected network, or the saved one while disconnected. `ip`, `bssid`, `rssi`, `channel` and `auth_mode` are present while connected. After a failed or lost connection, `last_error` is `"auth_failed"`, `"not_found"` or `"disconnected"` and `last_reason` is the ESP-IDF `wifi_err_reason_t`; the station retries every 10 s by itself.
- `ap`: `{active, ssid?, ip?, clients?}`. `ip` and `clients` (connected client count) are present while the SoftAP is active.

### `wifi.scan(options?)`
- Scans nearby networks, blocking the job for a few seconds; the scan cannot be cancelled once started.
- Returns an array of `{ssid, rssi, channel, auth_mode}` with the strongest access point of each SSID, sorted by `rssi` (dBm, higher is stronger). Hidden networks are omitted.
- `options.limit` caps the result, 1..32, default 20.
- Errors: `busy` (Wi-Fi is starting, scanning or switching networks), `failed`.

### `wifi.connect(ssid, password?, options?)`
- Saves the station credentials and switches to that network. `ssid` is 1..32 bytes; `password` is omitted or `""` for an open network, otherwise 8..63 bytes.
- First enrollment saves the credentials before connecting and keeps retrying after a 20 s timeout. Switching networks restores the previous settings if no IP address is obtained within 20 s.
- Returns `{ssid, ip}` once connected to the requested network.
- `options.timeout_ms` bounds the wait, 1000..120000, default 45000, and is further limited by the job deadline.
- Errors:
  - `auth_failed`: wrong password or incompatible security.
  - `not_found`: no network with this SSID is in range.
  - `timeout`: no IP address in time, or the wait ended while the switch was still running.
  - `busy`: another settings change is running.
  - `failed`: any other error, named in `message`.
- The connection wait raises the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) when the job is cancelled or its deadline passes; the network switch may continue in the background.
- After a connection error, check `wifi.status()` for the current network and connection state; after job termination, query it from a new job. Switching may briefly interrupt the current network and any connection over it, including the one that requested the switch.

### `wifi.watch()`
- Returns a watcher usable in `require("wait").any(...)`. Call `watch:take()` to dequeue `{event, reason?}` (`event` is `"sta_connected"`, `"sta_disconnected"`, `"ap_started"`, `"ap_stopped"` or `"config_applied"`) or `false` when empty. Release with `watch:close()` or `<close>`.

## Router events

Station link changes are published to the event router with `source = "wifi"` and `event_key = "sta"`:

| `event_type` | Payload |
| --- | --- |
| `connected` | `{"ssid": "...", "ip": "..."}` |
| `disconnected` | `{"reason": n}` with the `wifi_err_reason_t` of the disconnect |

`disconnected` is published once per lost connection, not for every reconnect attempt.

## Example

```lua
local wifi = require("wifi")

local networks = assert(wifi.scan({limit = 5}))
local result, err = wifi.connect(args.ssid, args.password)
if not result then
    return nil, err
end
return {ip = result.ip, nearby = networks, link = wifi.status().sta}
```
