# Mosaico Expansion Pin & Recipe Reference

Always obtain `info = assert(lease:info())` first and read pins from `info.pins` and the bus from `info.i2c_port`.
On ESP32-S31 boards, check `ch:is_calibrated()` before calling `ch:read_mv()`, falling back to `ch:read_raw()` on boards without ADC calibration eFuses.

## Header Pin Mapping

| Header Pin | Left (`rotated_180=false`) | Right (`rotated_180=true`) | Notes |
| --- | --- | --- | --- |
| `h1` | `55` | `49` (ES8311 I2S WS) | GPIO / ADC; reserved on right slot by ES8311 I2S |
| `h2` | `53` | `46` | GPIO / ADC |
| `h3` | `19` | `52` (ES8311 I2S DOUT) | GPIO; reserved on right slot by ES8311 I2S |
| `h4` | `48` | `47` | GPIO / ADC |
| `h5` | `18` | `54` (ES8311 I2S MCLK) | GPIO; reserved on right slot by ES8311 I2S |
| `h6` | `13` | `11` | GPIO |
| `h7` | `17` | `37` (ES8311 I2S BCLK) | GPIO; reserved on right slot by ES8311 I2S |
| `h8` | `12` | `10` | GPIO |
| `h9` | `16` | `40` (ES8311 I2S DIN) | GPIO; reserved on right slot by ES8311 I2S |
| `h10` | `14` | `39` | Default EEPROM `address_select_gpio` |
| `h11` | `15` | `38` | GPIO |
| `h12` | `4` | `5` | GPIO |
| `h13` | `33` | `59` (UART0 RX) | Reserved on right slot by UART0 console |
| `h15` | `34` | `58` (UART0 TX) | Reserved on right slot by UART0 console |

---

## 1. `relay` (`0x13`) — 4-Channel Relay

- **Pins**: CH1=`h2`, CH2=`h4`, CH3=`h6`, CH4=`h8` (`1` energized, `0` off).
- **v1.0 note**: `claim()` automatically enables `codec_3v3` for relay coil power.

```lua
local mosaico = require("mosaico_modules")
local gpio = require("gpio")
local time = require("time")
local lease <close> = assert(mosaico.claim({ type = "relay", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local ch1 <close> = gpio.new(p.h2, { mode = "output", level = 0 })
ch1:set_level(1) -- Energize relay channel 1
time.sleep_ms(500)
ch1:set_level(0) -- De-energize before releasing
```

## 2. `matrix_led` (`0x11`) — 8x8 RGB Matrix

- **Pins**: `DATA = h4`, 64x WS2812B LEDs (N-shaped index `idx = x * 8 + y`, 0-based; keep brightness low).

```lua
local mosaico = require("mosaico_modules")
local led_strip = require("led_strip")
local lease <close> = assert(mosaico.claim({ type = "matrix_led", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local strip = led_strip.new(p.h4, 64)
strip:set_pixel(0 * 8 + 0, 0, 24, 24) -- Light pixel (0, 0)
strip:refresh()
strip:close()
```

## 3. `side_power` (`0x23`) — Side Power Monitor

- **Pins**: `VBAT_ADC = h2`, `150k / 100k` resistor divider (`vbat_mv = adc_mv * 2.5`, 1S Li-ion or 2x AA).

```lua
local mosaico = require("mosaico_modules")
local adc = require("adc")
local lease <close> = assert(mosaico.claim({ type = "side_power", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local vbat <close> = adc.new(p.h2)
if vbat:is_calibrated() then
    print("Vbat(mV):", math.floor(vbat:read_mv() * 2.5 + 0.5))
else
    print("Vbat(raw):", vbat:read_raw())
end
```

## 4. `handle` (`0x04`) — Joystick Controller

- **Pins**: `X = h4`, `Y = h2` (`adc`); `KEY_B = h9` (active-high with `pull = "down"`, **left slot only** since right `h9=GPIO40` is reserved by ES8311 I2S DIN); `KEY_1 = h12`, `KEY_2 = h11`, `KEY_3 = h8`, `KEY_4 = h6` (active-low with `pull = "up"`).

```lua
local mosaico = require("mosaico_modules")
local adc = require("adc")
local gpio = require("gpio")
local lease <close> = assert(mosaico.claim("left", { type = "handle", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local ax <close> = adc.new(p.h4)
local ay <close> = adc.new(p.h2)
local kb <close> = gpio.new(p.h9, { mode = "input", pull = "down" })
local k1 <close> = gpio.new(p.h12, { mode = "input", pull = "up" })
local vx = ax:is_calibrated() and ax:read_mv() or ax:read_raw()
local vy = ay:is_calibrated() and ay:read_mv() or ay:read_raw()
print(vx, vy, kb:get_level() == 1, k1:get_level() == 0)
```

## 5. `rotary_knob` (`0x21`) — EC11 Encoder & LED Ring

- **Pins**: `ENC_A = h2`, `ENC_B = h4` (`pcnt.quadrature`), `ENC_SW = h6` (active-low with `pull = "up"`), `RGB_DATA = h11` (6 or 8 WS2812B LEDs).

```lua
local mosaico = require("mosaico_modules")
local pcnt = require("pcnt")
local gpio = require("gpio")
local led_strip = require("led_strip")
local lease <close> = assert(mosaico.claim({ type = "rotary_knob", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local enc <close> = pcnt.quadrature({ gpio_a = p.h2, gpio_b = p.h4, mode = "4x" })
enc:start()
local sw <close> = gpio.new(p.h6, { mode = "input", pull = "up" })
local ring = led_strip.new(p.h11, 8)
ring:set_pixel_hsv(0, 180, 255, 32)
ring:refresh()
ring:close()
```

## 6. `interaction` (`0x16`) — Interaction Board

- **Pins**: `LDR = h2` (`adc`), `IR_TX = h4` (`ir`), `KEY_L = h6`, `KEY_R = h8` (active-low with `pull = "up"`), `PIR = h12` (active-high with `pull = "down"`), `WS2812B = h11` (6 LEDs).

```lua
local mosaico = require("mosaico_modules")
local adc = require("adc")
local gpio = require("gpio")
local led_strip = require("led_strip")
local ir = require("ir")
local lease <close> = assert(mosaico.claim({ type = "interaction", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local ldr <close> = adc.new(p.h2)
local key_l <close> = gpio.new(p.h6, { mode = "input", pull = "up" })
local pir <close> = gpio.new(p.h12, { mode = "input", pull = "down" })
local strip = led_strip.new(p.h11, 6)
strip:set_pixel(0, 0, 20, 40)
strip:refresh()
strip:close()
local tx = ir.device({ tx_gpio = p.h4 })
tx:send(ir.protocol.get("nec"):encode({ address = 0x10, command = 0x20 }))
tx:close()
```

## 7. `ir_env` (`0x26`) — IR & Environmental Sensing

- **I2C**: AHT30 at `0x38` on `i2c.borrow(info.i2c_port)` (fixed address, max 1 module). If status (`0x71`) bit 3 is 0 after power-up, send `"\xBE\x08\x00"`. Trigger with `"\xAC\x33\x00"`, sleep `80 ms`, then read 7 bytes (byte 7 is CRC-8). When byte 1 bit 7 is 0: `rh = raw_rh / 1048576 * 100`, `temp_c = raw_t / 1048576 * 200 - 50`.
- **Pins**: `LDR = h2` (`adc`), `IR_TX = h6`, `IR_RX = h8` (`ir` / `ir_remote`).

```lua
local mosaico = require("mosaico_modules")
local i2c = require("i2c")
local time = require("time")
local lease <close> = assert(mosaico.claim({ type = "ir_env", timeout_ms = 1000 }))
local info = assert(lease:info())
local bus <close> = i2c.borrow(info.i2c_port)
local aht <close> = bus:device(0x38)
aht:write("\xAC\x33\x00")
time.sleep_ms(80)
local b1, b2, b3, b4, b5, b6 = string.byte(aht:read(7), 1, 6)
if (b1 & 0x80) == 0 then
    local raw_rh = (b2 << 12) | (b3 << 4) | (b4 >> 4)
    local raw_t = ((b4 & 0x0F) << 16) | (b5 << 8) | b6
    print(string.format("T=%.2fC RH=%.1f%%", raw_t * 200 / 1048576 - 50, raw_rh * 100 / 1048576))
end
```

## 8. `key_array` (`0x20`) — 4x4 / 3x3 Key Array

- **4x4 `74HC138` mode (default)**: `COL_A0 = h12`, `COL_A1 = h8` (binary column `0..3` output: `col & 1`, `(col >> 1) & 1`), `ROW0..3 = h2, h4, h6, h11` (`pull = "up"`, `0` = pressed).
- **3x3 direct-scan variant**: `ROW0..2 = h2, h4, h6`, `COL0..2 = h8, h12, h11` (drive one column `0`, others `1`).
- **RGB LEDs**: `RGB_DATA = h13`, 16x WS2812B (**left slot only**; right `h13=GPIO59` is UART0 RX).

```lua
local mosaico = require("mosaico_modules")
local gpio = require("gpio")
local lease <close> = assert(mosaico.claim({ type = "key_array", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local a0 <close> = gpio.new(p.h12, { mode = "output", level = 0 })
local a1 <close> = gpio.new(p.h8, { mode = "output", level = 0 })
local rows = {
    gpio.new(p.h2, { mode = "input", pull = "up" }),
    gpio.new(p.h4, { mode = "input", pull = "up" }),
    gpio.new(p.h6, { mode = "input", pull = "up" }),
    gpio.new(p.h11, { mode = "input", pull = "up" }),
}
a0:set_level(1); a1:set_level(0) -- Select column 1
print("row0 pressed:", rows[1]:get_level() == 0)
for _, r in ipairs(rows) do r:close() end
```

## 9. `lighting_ctrl` (`0x22`, `board_id = 1`) — Lighting Control v1 (4x4 RGB)

- **Pins**: Onboard 4x4 RGB on `h4` (`led_strip`), external strip on `h6`, 3x low-side MOSFET PWM (`PWM0 = h11`, `PWM1 = h8`, `PWM2 = h12` via `ledc`; stop to `0` before release), `VBAT_ADC = h2` (`2.5x` divider).

```lua
local mosaico = require("mosaico_modules")
local led_strip = require("led_strip")
local ledc = require("ledc")
local time = require("time")
local lease <close> = assert(mosaico.claim({ type = "lighting_ctrl", board_id = 1, timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local mat = led_strip.new(p.h4, 16)
mat:set_pixel(0, 16, 16, 16); mat:refresh()
local pwm0 <close> = ledc.new({ gpio = p.h11, frequency_hz = 5000, duty_percent = 20 })
pwm0:start()
time.sleep_ms(300)
pwm0:stop(0)
mat:clear(); mat:close()
```

## 10. `lighting_ctrl` (`0x22`, `board_id = 2`) — Lighting Control v2 (16x16 Monochrome Matrix)

- **I2C**: Dual `HTR3229` (IS31FL3729-compatible) on `i2c.borrow(info.i2c_port)` at `0x34` (left 8 cols) and `0x37` (right 8 cols), active-high shutdown pin `SDB = h4` (closing `sdb` on scope exit resets the pin and turns the matrix off).
- **Other pins**: External strip `h6`, 3x MOSFET PWM `h11, h8, h12`, `VBAT_ADC = h2` (`2.5x` divider).
- **HTR3229 init sequence**: Drive `SDB` high and wait `5 ms`; per chip write `0xCF=0x00` reset (wait `2 ms`) -> `0x90..0x9F` Scaling `0xFF` -> `0x01..0x80` (128 bytes `sw*16 + cs`) PWM -> `0xB0=0x33` de-ghost -> `0xB2=0x01` PWM freq -> `0xA1=gcc(0..64)` global current -> `0xA0=0x11` 8SWx16CS normal mode.

```lua
local mosaico = require("mosaico_modules")
local gpio = require("gpio")
local i2c = require("i2c")
local time = require("time")
local lease <close> = assert(mosaico.claim({ type = "lighting_ctrl", board_id = 2, timeout_ms = 1000 }))
local info = assert(lease:info())
local sdb <close> = gpio.new(info.pins.h4, { mode = "output", level = 1 })
time.sleep_ms(5) -- Wait for HTR3229 power-up exit from hardware shutdown
local bus <close> = i2c.borrow(info.i2c_port)
for _, addr in ipairs({ 0x34, 0x37 }) do
    local dev <close> = bus:device(addr)
    dev:write_byte(0x00, 0xCF)
    time.sleep_ms(2) -- Wait for software reset before writing registers
    dev:write(string.rep("\xFF", 16), 0x90)
    dev:write(string.rep("\x10", 128), 0x01) -- Light all pixels softly
    dev:write_byte(0x33, 0xB0)
    dev:write_byte(0x01, 0xB2)
    dev:write_byte(16, 0xA1)
    dev:write_byte(0x11, 0xA0)
end
time.sleep_ms(500) -- Keep matrix lit before <close> resets SDB
```

## 11. `motion_ctrl` (`0x25`) — Dual Motor + 4 Servos

- **Pins**: Motor A (`AIN1 = h8, AIN2 = h6`), Motor B (`BIN1 = h2, BIN2 = h4`, 20 kHz `mcpwm`); 50 Hz servos `SERVO1 = h12, SERVO2 = h11, SERVO3 = h13, SERVO4 = h15` (`ledc` 14-bit, `500..2500 us` = `2.5%..12.5%` duty; right-slot `h13`/`h15` conflict with UART0).

```lua
local mosaico = require("mosaico_modules")
local mcpwm = require("mcpwm")
local ledc = require("ledc")
local time = require("time")
local lease <close> = assert(mosaico.claim({ type = "motion_ctrl", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local motor_a <close> = mcpwm.new({ gpio_a = p.h8, gpio_b = p.h6, frequency_hz = 20000, duty_percent = 30, duty_percent_b = 0 })
motor_a:start()
local servo1 <close> = ledc.new({ gpio = p.h12, frequency_hz = 50, duty_resolution_bits = 14, duty_percent = 7.5 })
servo1:start()
time.sleep_ms(300)
motor_a:stop(); servo1:stop(0)
```

## 12. `drive_gen` (`0x27`) — Drive & Hand-Crank Generator

- **Safety interlock**: `DRIVE_CMD = h4` (`0` = default HARVEST mode, `1` = DRIVE mode; stop PWM and set back to `0` before release).
- **Other pins**: TMI8837 H-bridge `PWM1 = h6, PWM2 = h8` (`mcpwm`), quadrature Hall encoder `ENC_A = h11, ENC_B = h12` (`pcnt.quadrature`), storage capacitor ADC `VBUF_ADC = h2` (`220k / 100k` divider, `vbuf_mv = adc_mv * 3.2`).

```lua
local mosaico = require("mosaico_modules")
local gpio = require("gpio")
local adc = require("adc")
local mcpwm = require("mcpwm")
local pcnt = require("pcnt")
local lease <close> = assert(mosaico.claim({ type = "drive_gen", timeout_ms = 1000 }))
local p = assert(lease:info()).pins
local vbuf <close> = adc.new(p.h2)
local enc <close> = pcnt.quadrature({ gpio_a = p.h11, gpio_b = p.h12, mode = "4x" })
enc:start()
local mode <close> = gpio.new(p.h4, { mode = "output", level = 0 }) -- 0=HARVEST, 1=DRIVE
local bridge <close> = mcpwm.new({ gpio_a = p.h6, gpio_b = p.h8, frequency_hz = 20000, duty_percent = 0, duty_percent_b = 0 })
local vbuf_val = vbuf:is_calibrated() and math.floor(vbuf:read_mv() * 3.2 + 0.5) or vbuf:read_raw()
print(vbuf:is_calibrated() and "Vbuf(mV):" or "Vbuf(raw):", vbuf_val, "enc:", enc:get_count())
```
