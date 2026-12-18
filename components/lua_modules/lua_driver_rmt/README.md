# Lua RMT

This module exposes RMT symbol and byte transmit/receive to Lua for IR, pulses, and custom protocols.

## API

| Function | Purpose |
| --- | --- |
| `rmt.tx(opts)` | Create a TX channel (`gpio`, `resolution_hz?`, `mem_block_symbols?`, `invert_out?`, `with_dma?`, `bytes_encoder?`). |
| `rmt.rx(opts)` | Create an RX channel (`gpio`, `resolution_hz?`, `mem_block_symbols?`, `invert_in?`, `with_dma?`, `carrier_hz?`). |
| `tx:send(symbols, timeout_ms?, tx_opts?)` | Send symbol table array (`tx_opts = {loop_count?, eot_level?}`). |
| `tx:send_raw(bin_str, timeout_ms?, tx_opts?)` | Send packed 4-byte `rmt_symbol_word_t` binary string (zero symbol tables). |
| `tx:send_bytes(str, timeout_ms?, tx_opts?)` | Encode and send raw bytes using configured `bytes_encoder`. |
| `tx:stop()` | Stop an infinite (`loop_count = -1`) or active transfer and reset TX channel. |
| `rx:receive(timeout_ms?)` / `rx:receive_raw(timeout_ms?)` | Receive symbol table or packed binary string, or `nil, "timeout"`. |
| `rx:start()` / `rx:stop()` | Arm or disarm RX capture; `rx` supports `wait.any({ rx }, timeout_ms)`. |
| `rx:read(timeout_ms?)` / `rx:read_raw(timeout_ms?)` | Fetch captured symbols or binary string after `rx:start()`. |
| `handle:info()` / `handle:close()` | Return channel info table or release resources (supports `<close>`). |

## Options
- TX `opts`: `gpio` (required), `resolution_hz` (`1000000`), `mem_block_symbols` (`SOC_RMT_MEM_WORDS_PER_CHANNEL`), `trans_queue_depth` (`4`), `carrier_hz`, `carrier_duty` (`0.33`), `invert_out` (`false`), `with_dma` (`false`), `bytes_encoder = { bit0, bit1, msb_first? }`.
- RX `opts`: `gpio` (required), `resolution_hz` (`1000000`), `mem_block_symbols` (`SOC_RMT_MEM_WORDS_PER_CHANNEL`), `max_symbols` (`256`), `signal_range_min_ns` (`1250`), `signal_range_max_ns` (`32000000`), `invert_in` (`false`), `with_dma` (`false`), `carrier_hz`, `carrier_duty` (`0.33`).
- `tx_opts`: `loop_count` (`-1` for infinite loop until `tx:stop()`, `>= 0` finite), `eot_level` (`0` or `1`).

## Symbol format
Table entries: `{ level0 = 0|1, duration0 = ticks, level1 = 0|1, duration1 = ticks }`. Binary `send_raw` / `receive_raw` / `read_raw` strings pack each `rmt_symbol_word_t` as 4 little-endian bytes (`duration0[14:0] | level0[15] | duration1[30:16] | level1[31]` via `string.pack("<I4", ...)`).

## Example
```lua
local rmt = require("rmt")
local tx <close> = rmt.tx({ gpio = 4 })
tx:send_raw(string.pack("<I4", 500 | (1 << 15) | (500 << 16) | (0 << 31)))
```
