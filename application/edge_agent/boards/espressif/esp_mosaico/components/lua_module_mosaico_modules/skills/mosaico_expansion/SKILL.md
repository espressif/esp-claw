---
{
  "name": "mosaico_expansion",
  "description": "Discover, claim, and drive ESP-Mosaico expansion modules (relay, matrix LED, interaction, IR/env, rotary knob, key array, lighting control, motion control, drive/generator, side power, joystick) with automatic left/right pin mapping and v1.0/v1.2 compatibility. 发现、占用并驱动 ESP-Mosaico 左右扩展槽上的全部通用扩展板，自动适配左右槽镜像引脚与 v1.0/v1.2 主板差异。"
}
---

# ESP-Mosaico 扩展板驱动指南

操作具体扩展板前，请先读取 `{CUR_SKILL_DIR}/references/modules.md` 获取精确引脚映射、I2C 地址与最小 Lua 配方。若外设调用报错，直接向用户回报实际错误，不要猜测或反复改参重试。

## 所需内置 Lua 模块

- 必选：`mosaico_modules`
- 按模块按需使用：`gpio`、`i2c`、`adc`、`led_strip`、`pcnt`、`ledc`、`mcpwm`、`ir`、`ir_remote`、`time`

## 标准工作流

1. **查看扩展槽状态**：调用 `mosaico_modules.list()` 检查左右槽的 `presence`、`owner`、`board_variant`、`i2c_port` 与 `descriptor`（`type`、`board_id`、`board_name`）。
2. **独占空闲槽位**：若目标模块 `owner == "free"`，使用 `<close>` 变量占槽：
   ```lua
   local mosaico_modules = require("mosaico_modules")
   local lease <close>, err = mosaico_modules.claim({ type = "interaction", timeout_ms = 1000 })
   assert(lease, err and err.message)
   ```
   当同一 `type` 存在不同硬件版本（如 `lighting_ctrl` 的 `board_id = 1` 与 `2`）时，在 `claim()` 中显式传入 `board_id`。
3. **动态读取引脚与总线**：调用 `local info = assert(lease:info())`，始终通过 `info.pins.h1..h13` / `info.pins.h15` 和 `info.i2c_port` 访问硬件，禁止硬编码左右槽 GPIO 编号或 I2C 端口号。
4. **确定性清理释放**：退出前先关闭子设备与外设句柄，再依赖 `<close>` 或显式 `lease:release()` 归还槽位；涉及电机/舵机/PWM/继电器时务必先停机清零电平再释放。

## v1.0 / v1.2 主板与固定占用引脚兼容说明

- **I2C 总线**：始终使用 `local bus <close> = i2c.borrow(info.i2c_port)`（v1.0 为 `0`，v1.2 为 `1`），不要用 `i2c.new()` 重建子板总线。使用完毕必须先 `dev:close()`，再关闭 `bus`。
- **v1.0 供电轨**：`claim()` 在 v1.0 主板上会自动打开共用的 `codec_3v3`（`GPIO56`）扩展模块供电轨（v1.2 上为 no-op），无需手动操控电源引脚。
- **右槽 I2S 音频复用冲突**：板载 ES8311 I2S 独占 `GPIO49`/`GPIO52`/`GPIO54`/`GPIO37`/`GPIO40`，分别对应右槽 `h1`/`h3`/`h5`/`h7`/`h9`，这些脚位在右槽不可供 Lua 申请（例如使用 `handle` 摇杆的 `h9` 按键时需插在左槽）。
- **右槽 `h13`/`h15` 串口冲突**：默认 UART0 控制台占用 `GPIO59`/`GPIO58`，因此右槽 `info.pins.h13`（`59`）与 `info.pins.h15`（`58`）不可供 Lua 申请。使用 `key_array` 的 RGB 灯或 `motion_ctrl` 的 `SERVO3`/`SERVO4` 时，请将扩展板插在左槽。

## 支持的 12 块通用扩展板速查

| `type` | `type_id` | 核心功能 | 依赖 Lua 模块 |
| --- | --- | --- | --- |
| `relay` | `0x13` | 4 路高有效继电器 | `gpio` |
| `matrix_led` | `0x11` | 8×8 WS2812B 彩灯点阵 | `led_strip` |
| `side_power` | `0x23` | 电池电压检测（2.5x 分压） | `adc` |
| `handle` | `0x04` | 双轴摇杆与 5 路功能按键 | `adc`, `gpio` |
| `rotary_knob` | `0x21` | EC11 正交旋转编码器 + 按键 + 灯环 | `pcnt`, `gpio`, `led_strip` |
| `interaction` | `0x16` | 光敏、IR 发射、左右按键、PIR、6 颗 RGB | `adc`, `ir`, `gpio`, `led_strip` |
| `ir_env` | `0x26` | AHT30 温湿度 + 光敏 + IR 收发学习 | `i2c`, `adc`, `ir`, `ir_remote`, `time` |
| `key_array` | `0x20` | 4×4 译码/3×3 矩阵键盘 + 16 颗 RGB | `gpio`, `led_strip` |
| `lighting_ctrl` (`board_id=1`) | `0x22` | 4×4 RGB + 外接灯带 + 3 路 MOSFET + 电压 | `led_strip`, `ledc`, `adc` |
| `lighting_ctrl` (`board_id=2`) | `0x22` | 双 HTR3229 16×16 单色点阵 + 外接灯带 + 3 路 MOSFET | `i2c`, `gpio`, `time`, `led_strip`, `ledc`, `adc` |
| `motion_ctrl` | `0x25` | 双路 DRV8833 直流电机 + 4 路 50 Hz 舵机 | `mcpwm`, `ledc` |
| `drive_gen` | `0x27` | 发电/驱动模式继电器 + H 桥 + 编码器 + 储能电压 | `gpio`, `mcpwm`, `pcnt`, `adc` |

## 专用原生与边界模块

- **`camera` (`0x07`)**：由固件原生 `mosaico_camera_service` 自动占用并注册视频设备，直接通过 `camera` 模块或拍照能力使用，不要调用 `mosaico_modules.claim()` 抢占。
- **专有/重算力模块**：
  - `thermal` (`0x12`, MLX90640 `0x33`)：需解析 32×24 红外像素与 EEPROM 校准系数矩阵，建议使用原生 C 驱动。
  - `tof` (`0x10`, VL53L4CD/VL53L0X `0x29`, `XSHUT=h4`)：测距标定序列复杂且依赖厂商 ULD 状态机，建议使用原生 C 驱动。
  - `dual_nfc` (`0x28`, FSV9512 `0x28..0x2F`, `IRQ=h12`, `LED=h8`)：简单读卡可通过 `i2c` 轮询寄存器实现，卡片模拟与实时 IRQ 握手需原生驱动。
  - `touch_exp` (`0x24`, 仅支持左槽)：`TOUCH6` 复用地址选择线 `h10`（`GPIO14`），若需在 Lua 中调试需传 `use_slot_control_gpio = true, probe_while_claimed = true`；电容触摸与 4 点电阻屏扫描建议使用原生驱动。
