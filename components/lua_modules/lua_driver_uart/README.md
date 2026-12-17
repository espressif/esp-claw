# Lua UART

This module opens UART ports for asynchronous serial I/O and hardware flow control.

## API

| Function | Purpose |
| --- | --- |
| `uart.new(port, tx, rx, baud, opts?)` | Open UART (`tx` or `rx` may be `nil`; `opts` configures framing/buffers/flow control). |
| `u:read(len, timeout_ms?)` | Read up to `len` (`1..4096`) bytes (`timeout_ms` default `0` non-blocking). |
| `u:read_line(max_len?, timeout_ms?)` | Read until `\n` (`max_len` `1..1024`, `\n` retained). |
| `u:read_until(delim, max_len?, timeout_ms?)` | Read until `delim` (`1..32` bytes) or `max_len` (`1..4096`) or timeout (`1000` ms default). |
| `u:write(data)` | Write string or byte table (`0..4096` bytes); return bytes queued. |
| `u:wait_tx_done(timeout_ms?)` | Wait until TX FIFO/ringbuffer drains; return `true` or `false` on timeout. |
| `u:set_baudrate(baud)` | Update baud rate dynamically. |
| `u:available()` | Return buffered RX byte count. |
| `u:flush_input()` | Discard all buffered RX bytes. |
| `u:info()` | Return `{ port, tx, rx, rts, cts, baud }`. |
| `u:close()` | Release UART port and GPIOs (or use `<close>`). |

## Options table (`uart.new`)
- `data_bits`: `5..8` (default `8`); `parity`: `"none"` / `"even"` / `"odd"`; `stop_bits`: `1` or `2`
- `rx_buf_size`: `256..65536` (default `1024`); `tx_buf_size`: `0` or `256..65536` (default `0`)
- `rts` / `cts`: optional GPIO pins; `flow_ctrl`: `"none"` (default), `"rts"`, `"cts"`, `"rts_cts"`

## Notes
- Start from `port = 1` when UART0 is the console port (the active console UART is reserved in the hardware registry).

## Example
```lua
local uart = require("uart")
local u <close> = uart.new(1, 17, 18, 115200)
u:write("AT\r\n")
u:wait_tx_done(200)
local reply = u:read_until("\r\n", 128, 500)
print(reply)
```
