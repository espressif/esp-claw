# Lua I2C

This module exposes I2C master buses and 7-bit addressed devices with Repeated-Start transactions.

## API

| Function | Purpose |
| --- | --- |
| `i2c.new(port, sda, scl, freq_or_opts?)` | Create an I2C bus (`opts = {freq_hz?, internal_pullup?, glitch_ignore_cnt?, timeout_ms?}`). |
| `i2c.borrow(port)` | Borrow a board-initialized I2C bus without reconfiguring pins. |
| `bus:scan()` | Return array of 7-bit addresses (`0x01..0x7E`) that ACKed. |
| `bus:probe(addr [, timeout_ms])` | Probe a 7-bit address (`0..127`); return boolean. |
| `bus:reset()` | Reset the I2C master bus hardware FSM. |
| `bus:device(addr, clk_or_opts?)` | Attach a device (`opts = {clk_speed?, scl_wait_us?, timeout_ms?, disable_ack_check?}`). |
| `bus:info()` | Return `{ port, freq_hz, borrowed, device_count, timeout_ms }`. |
| `bus:close()` | Close the bus handle (close all child devices first, or use `<close>`). |
| `dev:read_byte(mem_addr?)` | Read one byte (`0..255`). |
| `dev:read(len, mem_addr?)` | Read `1..4096` bytes as a binary string. |
| `dev:write_byte(value, mem_addr?)` | Write one byte. |
| `dev:write(data, mem_addr?)` | Write a string or byte array table (up to `4096` bytes). |
| `dev:write_read(tx_data, rx_len, timeout_ms?)` | Repeated-Start transmit (`1..4096`) then receive (`1..4096`) as binary string. |
| `dev:address()` | Return the 7-bit I2C address. |
| `dev:info()` | Return `{ address, port, timeout_ms }`. |
| `dev:close()` | Release the device handle (or use `<close>`). |

## Details
- `i2c.new()` defaults: `freq_hz = 400000`, `internal_pullup = true`, `glitch_ignore_cnt = 7`, `timeout_ms = 1000`.
- `i2c.borrow()` cannot borrow a bus created by `i2c.new()`; reuse its Lua handle instead.
- `bus:device(addr, clk_or_opts?)` inherits bus `freq_hz` (`clk_speed = 0`) and `timeout_ms` when omitted.
- **Always close every device before closing its bus.** Lua GC and job exit also finalize handles.

## Reusable libraries
- `ssd1306`: Pure-Lua SSD1306 OLED helper (`require("ssd1306")`).
- `lib_si12t_touch`: Pure-Lua Si12T touch helper (`require("lib_si12t_touch")`).

## Example
```lua
local i2c = require("i2c")
local bus <close> = i2c.new(1, 4, 5, { freq_hz = 400000, timeout_ms = 500 })
if bus:probe(0x3C) then
    local dev <close> = bus:device(0x3C)
    local id = dev:write_read("\x00\x75", 1)
    print(string.byte(id, 1))
end
```
