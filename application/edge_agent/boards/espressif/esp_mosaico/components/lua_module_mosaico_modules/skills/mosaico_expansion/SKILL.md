---
{
  "name": "mosaico_expansion",
  "description": "Discover, claim, and drive ESP-Mosaico expansion modules (relay, matrix LED, interaction, IR/env, rotary knob, key array, lighting control, motion control, drive/generator, side power, joystick) with automatic left/right pin mapping and v1.0/v1.2 compatibility."
}
---

# ESP-Mosaico Expansion Modules

Before driving a specific expansion module, read `{CUR_SKILL_DIR}/references/modules.md` for exact header pins, I2C addresses, and minimal Lua recipes. If a peripheral call fails, report the actual error directly instead of guessing or retrying with different arguments.

## Required Built-in Lua Modules

- Required: `mosaico_modules`
- Per-module as needed: `gpio`, `i2c`, `adc`, `led_strip`, `pcnt`, `ledc`, `mcpwm`, `ir`, `ir_remote`, `time`

## Standard Workflow

1. **Inspect slot status**: Call `mosaico_modules.list()` to check `presence`, `owner`, `board_variant`, `i2c_port`, and `descriptor` (`type`, `board_id`, `board_name`) on both `left` and `right` slots.
2. **Claim a free slot exclusively**: When `owner == "free"`, claim with a to-be-closed variable:
   ```lua
   local mosaico_modules = require("mosaico_modules")
   local lease <close>, err = mosaico_modules.claim({ type = "interaction", timeout_ms = 1000 })
   assert(lease, err and err.message)
   ```
   Pass `board_id` explicitly when multiple hardware revisions share one `type` (such as `lighting_ctrl` `board_id = 1` vs `2`).
3. **Read mapped pins and I2C port dynamically**: Call `local info = assert(lease:info())`, and always use `info.pins.h1..h13` / `info.pins.h15` and `info.i2c_port`. Never hard-code left/right GPIO numbers or I2C port IDs.
4. **Release deterministically**: Close child I2C devices, peripheral handles, and stop motors/servos/PWMs/relays before exiting so `<close>` or `lease:release()` returns the slot cleanly. (`led_strip` and `ir.device` require explicit `:close()`, not `<close>`.)

## v1.0 / v1.2 Mainboard & Reserved Pin Notes

- **I2C bus**: Always borrow with `local bus <close> = i2c.borrow(info.i2c_port)` (`0` on v1.0, `1` on v1.2). Never recreate the expansion bus with `i2c.new()`. Always close child `dev` handles before closing `bus`.
- **v1.0 power rail**: `claim()` automatically enables the shared `codec_3v3` (`GPIO56`) expansion rail on v1.0 mainboards (a no-op on v1.2); no manual power GPIO control is needed.
- **Right-slot I2S audio conflict**: Onboard ES8311 I2S exclusively claims `GPIO49`/`GPIO52`/`GPIO54`/`GPIO37`/`GPIO40`, which mirror to right-slot `h1`/`h3`/`h5`/`h7`/`h9`. Those pins cannot be claimed by Lua in the right slot (for example, plug `handle` into the `left` slot to use its `h9` button).
- **Right-slot UART0 console conflict**: Default UART0 console claims `GPIO59`/`GPIO58`, which mirror to right-slot `h13`/`h15`. Plug `key_array` (RGB on `h13`) or `motion_ctrl` (`SERVO3`/`SERVO4` on `h13`/`h15`) into the `left` slot when using those pins.

## Supported General-Purpose Modules (12)

| `type` | `type_id` | Summary | Lua Modules |
| --- | --- | --- | --- |
| `relay` | `0x13` | 4 active-high relay channels | `gpio` |
| `matrix_led` | `0x11` | 8x8 WS2812B RGB matrix | `led_strip` |
| `side_power` | `0x23` | Battery monitor (2.5x divider) | `adc` |
| `handle` | `0x04` | Dual-axis joystick and 5 buttons | `adc`, `gpio` |
| `rotary_knob` | `0x21` | EC11 quadrature encoder, button, LED ring | `pcnt`, `gpio`, `led_strip` |
| `interaction` | `0x16` | LDR, IR TX, L/R buttons, PIR, 6 RGB LEDs | `adc`, `ir`, `gpio`, `led_strip` |
| `ir_env` | `0x26` | AHT30 temp/humidity, LDR, IR TX/RX | `i2c`, `adc`, `ir`, `ir_remote`, `time` |
| `key_array` | `0x20` | 4x4 mux / 3x3 direct keypad, 16 RGB LEDs | `gpio`, `led_strip` |
| `lighting_ctrl` (`board_id=1`) | `0x22` | 4x4 RGB, ext strip, 3x MOSFET PWM, VBAT | `led_strip`, `ledc`, `adc` |
| `lighting_ctrl` (`board_id=2`) | `0x22` | Dual HTR3229 16x16 matrix, ext strip, 3x PWM | `i2c`, `gpio`, `time`, `led_strip`, `ledc`, `adc` |
| `motion_ctrl` | `0x25` | Dual DRV8833 motors, 4x 50 Hz servos | `mcpwm`, `ledc` |
| `drive_gen` | `0x27` | Drive/harvest relay, H-bridge, encoder, VBUF | `gpio`, `mcpwm`, `pcnt`, `adc` |

## Native & Boundary Modules

- **`camera` (`0x07`)**: Automatically claimed by the native `mosaico_camera_service`. Use the `camera` module or camera skills directly; do not call `mosaico_modules.claim()` for it.
- **Native-recommended / complex modules**:
  - `thermal` (`0x12`, MLX90640 `0x33`): Requires 32x24 IR pixel interpolation and EEPROM calibration math; prefer a native C driver.
  - `tof` (`0x10`, VL53L4CD/VL53L0X `0x29`, `XSHUT=h4`): Ranging initialization relies on the vendor ULD state machine; prefer a native C driver.
  - `dual_nfc` (`0x28`, FSV9512 `0x28..0x2F`, `IRQ=h12`, `LED=h8`): Basic tag polling can use `i2c`, while card emulation and tight IRQ timing require native C.
  - `touch_exp` (`0x24`, `left` slot only): `TOUCH6` shares `h10` (`GPIO14`), requiring `use_slot_control_gpio = true, probe_while_claimed = true` if driven from Lua; capacitive/4-wire resistive scanning is best handled natively.
