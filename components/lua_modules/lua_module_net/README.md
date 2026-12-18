# Lua Net

IP-level network diagnostics through `local net = require("net")`. Use `wifi` for link status, scans and network switching.

## API

| Function | Behavior / return value |
| --- | --- |
| `resolve(host, options?)` | Resolve a host name or address literal; return an array of up to 8 address strings, or `nil, {code = "resolve_failed", message}`. |
| `ping(host, options?)` | Send ICMP echo requests and return the session summary below, or `nil, {code, message}`. |
| `tcp_probe(host, port, options?)` | Open a TCP connection to `port` (1–65535) and close it at once without sending data; return `{host, address, port, time_ms}` with the handshake time, or `nil, {code, message}`. |
| `ifinfo()` | Return an array with one table per network interface. |

`resolve`, `ping` and `tcp_probe` accept `family` in `options`: `"any"` (default, IPv4 preferred), `"ipv4"` or `"ipv6"`. The other options are integers:

| Function | Field | Default | Range |
| --- | --- | --- | --- |
| `ping` | `count` | 4 | 1–20 |
| `ping` | `interval_ms` | 1000 | 100–10000 |
| `ping` | `timeout_ms` | 1000 | 100–10000, per request |
| `ping` | `size` | 56 | 0–1400 payload bytes |
| `tcp_probe` | `timeout_ms` | 3000 | 100–30000 |

The `ping` result has `host`, `address`, `transmitted`, `received`, `loss_percent`, `time_ms` (sum of request round trips and timeouts), and `replies`. Each reply has `seq` and `replied`; answered requests also have `time_ms`, `bytes` and, for IPv4 targets, `ttl`. `min_ms`, `avg_ms` and `max_ms` are present when at least one reply arrived.

Each `ifinfo` entry has `key`, `up`, `default`, `dns` (array) and, when available, `desc`, `mac`, `hostname`, `ip`, `netmask`, `gateway` and `ipv6` (array, IPv6 builds only). IPv4 fields are omitted until an address is assigned.

## Example

```lua
local net = require("net")

local service, err = net.tcp_probe("example.com", 443)
if not service then
    return nil, err
end
local ping = net.ping("example.com", {count = 2})
return {connect_ms = service.time_ms, loss = ping and ping.loss_percent}
```

## Limits and errors

- Host names are 1–253 bytes. Invalid arguments and out-of-range options raise Lua errors.
- Name resolution blocks the calling job inside lwIP DNS for at most its configured retry window and cannot be cancelled while waiting.
- `.local` names resolve over mDNS when the device runs it; this may be absent.
- `ping` and `tcp_probe` use only the first resolved address. IPv6 zone suffixes such as `%sta` are not kept, so link-local targets are not bound to an interface.
- `ping` codes: `resolve_failed`, `no_memory`, `ping_failed` and `timeout` (session overran its time budget). An interrupted session ends after the current request; no partial summary is returned.
- `tcp_probe` codes: `resolve_failed`, `refused` (port closed), `unreachable` (no route), `timeout` (no answer before the per-call `timeout_ms`) and `failed`.
- `ping` and `tcp_probe` raise the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination) when the job is cancelled or its deadline passes.
- Many networks drop ICMP, so a failed `ping` alone does not prove a host is down; `tcp_probe` to a known service port is the stronger reachability check.
