# Lua Net

Network state and diagnostics through `local net = require("net")`, built on ESP-IDF `esp_netif`, `esp_wifi`, lwIP DNS and `esp_ping`.

## API

| Function | Behavior / return value |
| --- | --- |
| `resolve(host)` | Resolve a host name or address literal; return an array of up to 8 address strings, or `nil, {code = "resolve_failed", message}`. |
| `ping(host, options?)` | Send ICMP echo requests and return the session summary below, or `nil, {code, message}` when resolution or session setup fails. |
| `ifinfo()` | Return an array with one table per network interface. |
| `wifi()` | Return the Wi-Fi station link: `{connected}`, plus `ssid`, `bssid`, `rssi`, `channel` and `auth_mode` while connected. |

`ping` options, all integers:

| Field | Default | Range |
| --- | --- | --- |
| `count` | 4 | 1–20 |
| `interval_ms` | 1000 | 100–10000 |
| `timeout_ms` | 1000 | 100–10000, per request |
| `size` | 56 | 0–1400 payload bytes |

The `ping` result has `host`, `address`, `transmitted`, `received`, `loss_percent`, `time_ms` (sum of request round trips and timeouts), and `replies`. Each reply has `seq` and `replied`; answered requests also have `time_ms`, `bytes` and, for IPv4 targets, `ttl`. `min_ms`, `avg_ms` and `max_ms` are present when at least one reply arrived.

Each `ifinfo` entry has `key`, `up`, `default`, `dns` (array) and, when available, `desc`, `mac`, `hostname`, `ip`, `netmask`, `gateway` and `ipv6` (array, IPv6 builds only). IPv4 fields are omitted until an address is assigned.

## Example

```lua
local net = require("net")

local result, err = net.ping("example.com", {count = 2})
if not result then
    return nil, err
end
return {loss = result.loss_percent, avg = result.avg_ms, addresses = net.resolve("example.com")}
```

## Limits and errors

- Host names are 1–253 bytes. Invalid arguments and out-of-range options raise Lua errors.
- Name resolution blocks the calling job inside lwIP DNS for at most its configured retry window and cannot be cancelled while waiting.
- `ping` checks job cancellation and the deadline while it waits. An interrupted session raises a Lua error after the current request finishes; no partial summary is returned.
- Only the first resolved address is pinged. IPv6 zone suffixes such as `%sta` are not kept, so link-local targets are not bound to an interface.
