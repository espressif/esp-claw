# ESP-Mosaico

ESP-Mosaico is an ESP32-S31 development board with a 480 × 480 QSPI AMOLED, audio, motion sensing and two hot-pluggable expansion slots.

This board definition supports hardware revision v1.1 / v1.2. Revision v1.0 uses different I2C and LCD pins and is not supported.

## Hardware Overview

| Feature | Specification |
|---------|---------------|
| Chip | ESP32-S31 |
| Flash | 16MB QIO 80MHz |
| PSRAM | Octal 250MHz, with startup memory testing |
| Display | CO5300 480x480 QSPI AMOLED, RGB565 |
| Touch | CST9217 |
| Audio | ES8311 with onboard microphone and speaker amplifier |
| Motion | BMI270 6-axis IMU, 2 × BMM150 magnetometer |
| Battery | BQ27220 fuel gauge |
| Input / feedback | BOOT, AI and power buttons, vibration motor |
| Camera | Reserved DVP wiring; firmware support currently disabled |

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

Camera support is currently disabled. The reserved left-slot wiring is retained for future adaptation; camera discovery and capture are not part of this board configuration.

## TCP receive settings

Mosaico defaults to a 23,040-byte TCP receive window and 18 receive queue slots
per TCP socket. Socket receive queues allocate their FreeRTOS control block and
slots in PSRAM and release them when lwIP deletes the queue. The shared TCP/IP
thread mailbox stays in internal RAM for ISR posting.

An existing Mosaico `sdkconfig` can override the board defaults. Set
`CONFIG_LWIP_TCP_WND_DEFAULT=23040` and `CONFIG_LWIP_TCP_RECVMBOX_SIZE=18` there
to apply the new settings to an incremental build.

## Vibe Mode integration

This board keeps the retained Vibe Mode maintenance firmware and is updated
through ESP-Iris. Only this board loads Iris and the product bootloader; camera
support is disabled. Use ESP-IDF 6.2 commit
`0dbf385b4a1ca51336b1961d9ce440f75cc0cb9f`, matching Vibe Mode.

```sh
# From application/edge_agent
python3 boards/espressif/esp_mosaico/mosaico.py setup
idf.py bmgr -c ./boards -b esp_mosaico
idf.py build system-update-bundle mosaico-install-bundle
```

`setup` clones the `esp-mosaico-utils` revision pinned in `utils.lock.json` into
`.deps/` and creates the Iris host environment; it never accesses a device. The
reviewed Vibe Mode images come from `.deps/esp-mosaico-utils/firmware/recovery/`.

Initial installation (erases DATA; back up first, and erase the flash once when
migrating from the standard ESP-Claw layout):

```sh
python3 boards/espressif/esp_mosaico/mosaico.py recover --source reviewed
python3 boards/espressif/esp_mosaico/mosaico.py iris system-update --bundle build/edge_agent-install.irisfw
```

Routine updates keep DATA:

```sh
python3 boards/espressif/esp_mosaico/mosaico.py iris system-update --project .
python3 boards/espressif/esp_mosaico/mosaico.py iris app-update --project .
python3 boards/espressif/esp_mosaico/mosaico.py iris logs
```

Iris owns the application USB link; the ESP-Claw REPL stays on UART.

| Partition | Address | Size |
|---|---|---|
| Partition table | `0x8000` | 4 KiB |
| `otadata` | `0x9000` | 8 KiB |
| `phy_init` | `0xB000` | 4 KiB |
| `sysmeta` | `0xC000` | 80 KiB |
| `vibe_mode` (`app/test`) | `0x20000` | 1792 KiB |
| `coredump` | `0x1E0000` | 128 KiB |
| `nvs` | `0x200000` | 64 KiB |
| `main_app` (`app/ota_0`) | `0x210000` | 6 MiB |
| `system` | `0x810000` | 3 MiB |
| `storage` (DATA) | `0xB10000` | 5056 KiB |
