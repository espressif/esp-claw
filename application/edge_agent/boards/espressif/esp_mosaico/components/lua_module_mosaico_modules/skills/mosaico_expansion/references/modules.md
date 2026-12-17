# Mosaico 通用扩展板引脚与配方参考

所有扩展板脚本均应先通过 `lease:info()` 获取 `info`，并从 `info.pins` 与 `info.i2c_port` 取值。
ESP32-S31 开发板使用 ADC 电压前务必检查 `ch:is_calibrated()`；未烧录校准 eFuse 的样片应回退使用 `ch:read_raw()`。

## 连接器引脚映射速查

| 排针脚 | 左槽 (`rotated_180=false`) | 右槽 (`rotated_180=true`) | 备注 |
| --- | --- | --- | --- |
| `h1` | `55` | `49` (ES8311 I2S WS) | 通用 GPIO / ADC；右槽被板载 I2S 独占 |
| `h2` | `53` | `46` | 通用 GPIO / ADC |
| `h3` | `19` | `52` (ES8311 I2S DOUT) | 通用 GPIO；右槽被板载 I2S 独占 |
| `h4` | `48` | `47` | 通用 GPIO / ADC |
| `h5` | `18` | `54` (ES8311 I2S MCLK) | 通用 GPIO；右槽被板载 I2S 独占 |
| `h6` | `13` | `11` | 通用 GPIO |
| `h7` | `17` | `37` (ES8311 I2S BCLK) | 通用 GPIO；右槽被板载 I2S 独占 |
| `h8` | `12` | `10` | 通用 GPIO |
| `h9` | `16` | `40` (ES8311 I2S DIN) | 通用 GPIO；右槽被板载 I2S 独占 |
| `h10` | `14` | `39` | 默认作为 EEPROM `address_select_gpio` |
| `h11` | `15` | `38` | 通用 GPIO |
| `h12` | `4` | `5` | 通用 GPIO |
| `h13` | `33` | `59` (UART0 RX) | 右槽默认被控制台串口占用 |
| `h15` | `34` | `58` (UART0 TX) | 右槽默认被控制台串口占用 |

---

## 1. `relay` (`0x13`) — 4 路继电器

- **引脚**：CH1=`h2`, CH2=`h4`, CH3=`h6`, CH4=`h8`（高电平 `1` 吸合，低电平 `0` 断开）。
- **v1.0 注意**：`claim()` 会自动开启 `codec_3v3` 为继电器线圈供电。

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

## 2. `matrix_led` (`0x11`) — 8×8 RGB 点阵

- **引脚**：`DATA = h4`，共 64 颗 WS2812B（N 型布线，0-based 索引 `idx = x * 8 + y`，建议低亮度防过流）。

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

## 3. `side_power` (`0x23`) — 侧边电源监测

- **引脚**：`VBAT_ADC = h2`，电阻分压 `150k / 100k`，实际电池电压 `vbat_mv = adc_mv * 2.5`（支持 1S 锂电或 2 节 AA 电池）。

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

## 4. `handle` (`0x04`) — 摇杆手柄

- **引脚**：摇杆 `X = h4`, `Y = h2`（`adc`）；按键 `KEY_B = h9`（高有效下拉，**仅左槽可用**，右槽 `h9=GPIO40` 被板载 ES8311 I2S DIN 占用），`KEY_1 = h12`, `KEY_2 = h11`, `KEY_3 = h8`, `KEY_4 = h6`（均低有效，配 `pull = "up"`）。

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

## 5. `rotary_knob` (`0x21`) — EC11 旋钮与灯环

- **引脚**：`ENC_A = h2`, `ENC_B = h4`（`pcnt.quadrature`），`ENC_SW = h6`（低有效上拉），`RGB_DATA = h11`（6 颗或 8 颗 WS2812B）。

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

## 6. `interaction` (`0x16`) — 多功能交互板

- **引脚**：`LDR = h2`（`adc`），`IR_TX = h4`（`ir`），`KEY_L = h6`, `KEY_R = h8`（低有效上拉），`PIR = h12`（高有效下拉），`WS2812B = h11`（6 颗）。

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

## 7. `ir_env` (`0x26`) — 红外与温湿度光感

- **I2C**：AHT30 地址 `0x38`（`i2c.borrow(info.i2c_port)`，固定地址不可左右槽同时插两块）。首次上电若状态字节（读 `0x71`）bit3 未校准，可先写 `"\xBE\x08\x00"` 初始化；常规触发测量写 `"\xAC\x33\x00"`，延时 `80 ms` 后读 `7` 字节（第 7 字节为 CRC-8）；若首字节 bit7 为 0 则数据就绪：`rh = raw_rh / 1048576 * 100`，`temp_c = raw_t / 1048576 * 200 - 50`。
- **引脚**：`LDR = h2`（`adc`），`IR_TX = h6`，`IR_RX = h8`（`ir` / `ir_remote`）。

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

## 8. `key_array` (`0x20`) — 4×4 / 3×3 按键阵列

- **4×4 译码模式（默认 74HC138）**：`COL_A0 = h12`, `COL_A1 = h8`（输出 `0..3` 二进制列选，`level = col & 1`, `(col >> 1) & 1`），`ROW0..3 = h2, h4, h6, h11`（`pull = "up"`，读到 `0` 为按下）。
- **3×3 直扫模式（低配版）**：`ROW0..2 = h2, h4, h6`，`COL0..2 = h8, h12, h11`（轮流将单列置 `0`、其余置 `1` 读行）。
- **RGB 灯**：`RGB_DATA = h13`，16 颗 WS2812B（**仅左槽可用**，右槽 `h13=GPIO59` 被串口占用）。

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

## 9. `lighting_ctrl` (`0x22`, `board_id = 1`) — 灯光控制板 1（4×4 RGB）

- **引脚**：板载 4×4 RGB `h4`（16 颗 `led_strip`）、外接 WS2812B 接口 `h6`、3 路低边 MOSFET PWM `PWM0 = h11, PWM1 = h8, PWM2 = h12`（`ledc`，注意默认关断设为 `duty_percent = 0`）、电源检测 `VBAT_ADC = h2`（`2.5x` 分压）。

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

## 10. `lighting_ctrl` (`0x22`, `board_id = 2`) — 灯光控制板 2（16×16 单色矩阵）

- **I2C**：双 `HTR3229`（IS31FL3729 兼容）位于 `i2c.borrow(info.i2c_port)`，地址 `0x34`（左 8 列）与 `0x37`（右 8 列），硬件关断脚 `SDB = h4`（高电平有效；退出 `<close>` 释放 `sdb` 会重置引脚使点阵熄屏）。
- **其他接口**：外接灯带 `h6`、3 路 MOSFET PWM `h11, h8, h12`、`VBAT_ADC = h2`（`2.5x` 分压）。
- **HTR3229 初始化序列**：拉高 `SDB` 并延时 `5 ms` 后，对每颗芯片写：`0xCF=0x00` 复位（延时 `2 ms`）→ `0x90..0x9F` Scaling 写 `0xFF` → `0x01..0x80`（128 字节 `sw*16 + cs`）PWM 值 → `0xB0=0x33` 去鬼影 → `0xB2=0x01` PWM 频率 → `0xA1=gcc(0..64)` 全局电流 → `0xA0=0x11` 使能 8SW×16CS。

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

## 11. `motion_ctrl` (`0x25`) — 双电机 + 4 舵机

- **引脚**：Motor A (`AIN1 = h8, AIN2 = h6`)、Motor B (`BIN1 = h2, BIN2 = h4`，20 kHz `mcpwm`)；50 Hz 舵机 `SERVO1 = h12, SERVO2 = h11, SERVO3 = h13, SERVO4 = h15`（`ledc` 14-bit，`500~2500 us` 对应占空比 `2.5%~12.5%`；注意右槽 `h13/h15` 被 UART0 占用）。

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

## 12. `drive_gen` (`0x27`) — 驱动与手摇发电

- **安全互锁**：`DRIVE_CMD = h4`（输出 `0` 为默认 HARVEST 发电模式，输出 `1` 切换为 DRIVE 电机驱动模式；释放前切回 `0` 并停止 PWM）。
- **其他引脚**：TMI8837 H 桥 `PWM1 = h6, PWM2 = h8`（`mcpwm`），正交霍尔编码器 `ENC_A = h11, ENC_B = h12`（`pcnt.quadrature`），储能电容检测 `VBUF_ADC = h2`（`220k / 100k` 分压，`vbuf_mv = adc_mv * 3.2`）。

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
