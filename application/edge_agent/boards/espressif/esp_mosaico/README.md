# ESP-Mosaico

ESP-Mosaico is an ESP32-S31 development board with a 480 × 480 QSPI AMOLED, audio, motion sensing and two hot-pluggable expansion slots.

This board definition supports hardware revision v1.1 / v1.2. Revision v1.0 uses different I2C and LCD pins and is not supported.

## Hardware Overview

| Feature | Specification |
|---------|---------------|
| Chip | ESP32-S31 |
| Flash | 16MB QIO 80MHz |
| PSRAM | Octal 250MHz |
| Display | CO5300 480x480 QSPI AMOLED, RGB565 |
| Touch | CST9217 |
| Audio | ES8311 with onboard microphone and speaker amplifier |
| Motion | BMI270 6-axis IMU, 2 × BMM150 magnetometer |
| Battery | BQ27220 fuel gauge |
| Input / feedback | BOOT, AI and power buttons, vibration motor |
| Camera | Optional DVP module (OV3640 / SC101IOT), left expansion slot only |

## GPIO Mapping

All I2C addresses are 7-bit.

| Function | GPIO / address |
|----------|----------------|
| I2C0 | SDA 56, SCL 3 |
| Touch | I2C `0x5A`, INT 6 |
| ES8311 | I2C `0x19`; MCLK 54, BCLK 37, WS 49, DOUT 52, DIN 40, PA 45 |
| BMI270 | I2C `0x69` |
| BMM150 | I2C `0x11` (`magnetometer_sensor`), `0x12` (`magnetometer_sensor_2`) |
| BQ27220 | I2C `0x55` |
| LCD QSPI (SPI2) | SCLK 42, CS 50, D0 36, D1 51, D2 35, D3 9, RST 44 |
| 3.3 V rail enable | 60, active low |
| Buttons | BOOT 61, AI 7, power 57 (active low) |
| Vibration motor | 8, active high |

## Expansion Slots

Both slots share the I2C bus (SDA 0, SCL 1 on dedicated I2C1, not described in this board definition). The six general-purpose signals are `53, 48, 13, 12, 14, 4` on the left slot and `46, 47, 11, 10, 39, 5` on the right slot.

The camera module uses the left slot only:

| Signal | GPIO |
|--------|------|
| D0 – D7 | 16, 15, 33, 4, 14, 12, 18, 13 |
| VSYNC / HREF / PCLK | 55 / 19 / 17 |
| RESET / PWDN | 53 / 48 |

The optional camera device is initialized on demand and is not probed during boot when no camera module is installed.

## Limitations

- This firmware uses the standard ESP-Claw partition table and bootloader. Flashing it overwrites the ESP-Mosaico factory bootloader, Vibe Mode and recovery partitions. Restore them with the ESP-Mosaico factory image.
- The onboard SPI NAND is not used. The writable DATA root is the internal flash `storage` partition.
- Panel brightness is fixed: the CO5300 is controlled by DCS commands and there is no LEDC backlight.
