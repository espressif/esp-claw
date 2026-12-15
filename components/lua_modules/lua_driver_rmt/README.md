# Lua RMT

This module exposes raw RMT symbol transmit and receive to Lua. Use it for protocol libraries that need precise pulses, such as IR, LED strips, pulse capture, or custom one-wire protocols.

## API

| Function | Purpose |
| --- | --- |
| `rmt.tx(opts)` | Create an RMT transmit channel handle. |
| `rmt.rx(opts)` | Create an RMT receive channel handle. |
| `tx:send(symbols, timeout_ms?)` | Transmit raw RMT symbols. |
| `rx:receive(timeout_ms?)` | Receive raw symbols, or `nil, err`. |
| `rx:start()` | Arm RX capture before an external or loopback trigger. |
| `rx:read(timeout_ms?)` | Fetch captured symbols after `rx:start()`, or `nil, err`. |
| `handle:info()` | Return channel configuration (`mode`, `gpio`, `resolution_hz`, `mem_block_symbols`, ...). |
| `handle:close()` | Release the RMT channel and GPIO resources. |

## Details

- Import it with `local rmt = require("rmt")`
- Create a TX channel with `local tx = rmt.tx({ gpio = 4 })`
- Create an RX channel with `local rx = rmt.rx({ gpio = 5 })`
- Send raw symbols with `tx:send(symbols [, timeout_ms])`
- Receive raw symbols with `local symbols, err = rx:receive(timeout_ms)`
- For loopback or externally triggered captures, arm RX first with `rx:start()`,
  then fetch the result with `local symbols, err = rx:read(timeout_ms)`
- Inspect configuration with `handle:info()`
- Close handles with `handle:close()`

Use `handle:close()` for prompt release; Lua GC and job exit also finalize handles. If close fails, retry it before reusing the channel or GPIO. After a TX timeout, close the handle before creating a replacement.

GPIO4 and GPIO5 are example pins. Select available pins with the required input/output capability on your board.

## TX options

| Field               | Type    | Default | Meaning                         |
|---------------------|---------|---------|---------------------------------|
| `gpio`              | integer | required | Output GPIO                     |
| `resolution_hz`     | integer | `1000000` | RMT tick resolution             |
| `mem_block_symbols` | integer | `64`    | RMT memory block size           |
| `trans_queue_depth` | integer | `4`     | Pending transmit queue depth    |
| `carrier_hz`        | integer | unset   | Optional carrier frequency      |
| `carrier_duty`      | number  | `0.33`  | Carrier duty cycle, `0.0-1.0`   |

## RX options

| Field                 | Type    | Default | Meaning                         |
|-----------------------|---------|---------|---------------------------------|
| `gpio`                | integer | required | Input GPIO                      |
| `resolution_hz`       | integer | `1000000` | RMT tick resolution             |
| `mem_block_symbols`   | integer | `128`   | RMT memory block size           |
| `max_symbols`         | integer | `256`   | Maximum captured symbols        |
| `signal_range_min_ns` | integer | `1250`  | Shorter pulses are filtered     |
| `signal_range_max_ns` | integer | `32000000` | Longer idle ends a receive   |

## Symbol format

Each symbol is a table:

- `level0`: `0` or `1`
- `duration0`: RMT ticks
- `level1`: `0` or `1`
- `duration1`: RMT ticks

At the default `1000000` Hz resolution, one tick is one microsecond.

## Example

```lua
local rmt = require("rmt")

local tx = rmt.tx({ gpio = 4, carrier_hz = 38000 })
tx:send({
    { level0 = 1, duration0 = 9000, level1 = 0, duration1 = 4500 },
    { level0 = 1, duration0 = 560,  level1 = 0, duration1 = 560 },
})
tx:close()
```
