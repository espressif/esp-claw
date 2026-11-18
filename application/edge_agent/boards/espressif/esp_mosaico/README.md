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

## Vibe Mode integration

This board always uses retained Vibe Mode ABI 2. Other boards do not load Iris,
its host tools, or the product bootloader. Camera support remains disabled.
The pinned utils revision is recorded in `utils.lock.json`; run setup explicitly
instead of downloading dependencies during every firmware configuration.

Use ESP-IDF 6.2 commit `0dbf385b4a1ca51336b1961d9ce440f75cc0cb9f`,
matching the retained Vibe Mode firmware. It includes the PSRAM ECC reset fix
(`938833c3b82`), which clears ECC permissions left by a previous image across
software resets. Keep this SDK selection local to Mosaico builds.

The pinned SDK needs the board-local workarounds in `idf_compat.cmake`:

- Newlib aliases its FILE-pool, environment and allocator locks. `fclose` holds
  the FILE-pool lock while entering FATFS, while raw Rust FATFS writes enter
  `get_fattime`/`localtime_r` and acquire the environment lock. Concurrent writes
  can deadlock HTTP, the Agent and the display clock. Give the FILE pool a
  separate, initialized recursive mutex; retain Newlib's other lock semantics.
- SPI LCD IO embeds transaction descriptors read and modified by the SPI ISR.
  Ordinary `calloc` puts this object in PSRAM with `ALWAYSINTERNAL=0`; matching
  Core Dumps show a load access fault in `spi_trans_dma_error_check`. Allocate
  this control object in internal RAM. Pixel buffers still use PSRAM.
- Enable `CONFIG_I2S_ISR_IRAM_SAFE` so the SDK also allocates audio controller,
  channel and ISR control state in internal RAM.
- Use the SDK's PSRAM Wi-Fi receive profile: 16 static RX buffers, 32 dynamic
  RX buffers and a 16-frame Block Ack window. The shared constrained 3/6/3
  profile is not used on this board. Stress testing with that profile lost
  network reception while USB diagnostics and the application tasks stayed live.

When MCP is compiled, the board generates a lifecycle-owned mDNS variant: network
tables, queues and parser/transmit scratch state are allocated dynamically in
PSRAM when the responder starts and freed on shutdown. Only the singleton root
and ownership reservation remain in external BSS. FreeRTOS dynamically allocates
the task control block internally and the stack in PSRAM. The build check rejects
any MCP/mDNS internal static allocation and verifies unique patched source builds.
`tools/test_mdns_dynamic.py` checks every allocation failure and 100 teardown cycles
under ASan/UBSan. `CONFIG_APP_CLAW_MCP_STACK_PSRAM` defaults on
with this board's external-stack and Flash-auto-suspend configuration and places
the independent MCP HTTP task's 12 KiB stack in PSRAM. Allocation failure fails
listener startup without falling back to an internal stack.

Stopping the MCP listener also releases its mDNS responder. A later MCP discovery
query can restart it under the shared handle's mutex; persistent query results
have their own copied storage. Dynamic internal TCB and synchronization costs
still exist while the service runs, even when internal static overhead is zero.

Only the Mosaico build substitutes these SDK translation units, generating
them under `build/mosaico_idf_compat/`. The SDK checkout stays untouched. If a
required patch location changes, configuration fails until it is reviewed.
`check-build` verifies separate linked lock addresses, patched compilation and
the driver settings. Defaults do not override saved values; existing `sdkconfig`
files must also apply these settings, or configuration fails with instructions:

```ini
CONFIG_I2S_ISR_IRAM_SAFE=y
CONFIG_ESP_WIFI_STATIC_RX_BUFFER_NUM=16
CONFIG_ESP_WIFI_DYNAMIC_RX_BUFFER_NUM=32
CONFIG_ESP_WIFI_RX_BA_WIN=16
CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y
CONFIG_ESP_IRIS_WIRE_BUFFERS_PSRAM=y
CONFIG_ESP_IRIS_USB_FIFO_PSRAM=y
CONFIG_ESP_IRIS_LOG_RING_STORAGE_INTERNAL=n
CONFIG_ESP_IRIS_LOG_RING_STORAGE_PSRAM=y
CONFIG_SPI_FLASH_PLACE_FUNCTIONS_IN_IRAM=n
```

The internal DRAM profile places SDK-supported network BSS, application objects
marked `EXT_RAM_BSS_ATTR` (including task-only HTTP state), Iris wire buffers,
USB CDC software FIFOs and the retained log ring in PSRAM. Frame, FIFO and log
capacities stay unchanged. The pinned SDK includes the
XIP/external-BSS linker fix (`c566ace1f66`). Flash auto-suspend remains enabled;
optional Flash driver code and constants use mapped memory. ISR control state,
USB DMA buffers and synchronization objects that require internal RAM stay
internal. The application must not enable Iris OTA or System Update writers;
routine firmware updates continue through retained Vibe Mode.

`check-build` limits internal `.dram0.data + .dram0.bss` to 52,240 bytes,
at least 60 KiB below the previous 113,680-byte image. IRAM changes are excluded
from this budget. The validated profile uses 51,128 bytes (31,088 data and
20,040 BSS), releasing 62,552 bytes of internal static DRAM. The PSRAM log ring
remains included in Core Dumps, but logs
may be unavailable after PSRAM, cache or MSPI corruption.

```sh
# From application/edge_agent, with ESP-IDF 6.2 exported:
python3 boards/espressif/esp_mosaico/mosaico.py setup
idf.py bmgr -c ./boards -b esp_mosaico
idf.py build
idf.py system-update-bundle mosaico-install-bundle
python3 boards/espressif/esp_mosaico/mosaico.py check-build build
```

Mosaico Tools uses the application's standard `build/` directory for project
updates and automatic BIN/ELF/MAP archiving. If that directory previously built
another chip, use the normal IDF clean/target-switch procedure first. An explicit
`idf.py -B build_mosaico ...` is supported for isolated builds; pass that build
directory to `check-build` and use `--bundle` with its `.irisfw` file to install.
Bundle-only installation does not automatically archive project ELF/MAP files;
keep the matching build directory for local decoding, or use the standard build
and project update flow for Gateway-managed crash decoding.

### Initial installation (explicitly overwrites application DATA)

Back up device Flash/configuration/files before changing layouts. Current
standalone ESP-Claw images cannot be flashed over this layout. When migrating
from the standalone layout, back up first, enter ROM Download Mode and explicitly
wipe the incompatible layout before `recover` (for example,
`python -m esptool --chip esp32s31 --port PORT erase-flash`). This is a one-time,
destructive migration step, not a routine update. In particular, old firmware
bytes may occupy the new application NVS address; moving the partition table
alone does not initialize NVS. A blank board does not need a second erase.

```sh
python3 boards/espressif/esp_mosaico/mosaico.py recover --source reviewed
python3 boards/espressif/esp_mosaico/mosaico.py iris system-update --bundle build/edge_agent-install.irisfw
```

The reviewed base installation provides Vibe Mode and its bootloader first.
The separate **install** bundle supplies the custom partition table, ESP-Claw,
SYSTEM and the initial FATFS/wear-levelled DATA image. It is not a routine update:
reapplying it replaces user DATA. The `nvs` partition moves to `0x200000`; existing
NVS does not migrate automatically. A compatible NVS export/restore is separate.

### Routine updates and diagnostics

```sh
# Application + SYSTEM; writable DATA and application NVS are preserved.
python3 boards/espressif/esp_mosaico/mosaico.py iris system-update --project .
# Code only; requires the complete installed partition table to match.
python3 boards/espressif/esp_mosaico/mosaico.py iris app-update --project .
python3 boards/espressif/esp_mosaico/mosaico.py iris logs
python3 boards/espressif/esp_mosaico/mosaico.py iris memory
python3 boards/espressif/esp_mosaico/mosaico.py iris crash
```

WebIM regression uses real WebSocket subscriptions, new sessions, Unicode
messages, LLM replies and read-only Lua tools. It checks HTTP responsiveness,
stream completion, persisted replies and an unchanged Boot ID. Each successful
round deletes its own session to release its LLM socket; a failed round keeps
its session for diagnosis:

```sh
boards/espressif/esp_mosaico/.deps/host-env/bin/python \
  boards/espressif/esp_mosaico/tools/stress_webim.py http://DEVICE_IP \
  --rounds 12 --report .gateway/diagnostics/webim-regression.json
```

`edge_agent-system-update.irisfw` contains only the partition table, application
and SYSTEM. Native `idf.py flash` also excludes DATA and Vibe Mode; it includes
the product bootloader and is intended for an already compatible base install.
Monitor and Gateway must not own the same serial port simultaneously.

Iris exclusively owns application USB (CDC0 control/logs and CDC1 bulk data).
The existing ESP-Claw REPL remains on UART; Iris does not read that UART or use
USB Serial/JTAG. Logs and crash capture start through Iris; task-memory snapshots
are enabled on demand. Startup health is accepted only after the local ESP-Claw
runtime starts successfully, without waiting for an LLM response or Wi-Fi login.
Failures before that point are not automatically marked healthy. Paused runtime
migration likewise requires diagnosis before acceptance.

### Hang diagnostics without restarting

Board-owned, fixed line-buffered Iris streams keep background logs alive after
`app_main` returns. A global `ESP_LOG` bridge covers pre-existing tasks; new tasks
inherit the persistent streams. Agent markers include Session/turn ids and tool
names, without arguments or result bodies. Unbuffered formatting is avoided to
keep newlib's temporary formatting buffers off small event-task stacks.

Board RPC service `0x434c` exposes task names/states/priorities/stack watermarks
(method 2), asynchronous all-task backtrace capture/status/release (method 3),
and generation-checked snapshot chunks (method 4). It does not acquire Lua,
Agent, HTTP or LVGL locks. Capture briefly pauses scheduling through the SDK
unwinder; it does not restart the device. The 32 KiB internal-RAM buffer and
8 KiB worker stack are allocated only on request. The collector releases the
buffer after saving the snapshot. Truncation is reported explicitly; ROM or
vendor code without frame pointers may end a trace before its full caller chain.

```sh
python3 boards/espressif/esp_mosaico/tools/collect_diagnostics.py \
  --device-id DEVICE_ID --elf /path/to/matching/edge_agent.elf \
  --output /path/to/capture
```

Export ESP-IDF for `riscv32-esp-elf-addr2line`, or pass `--addr2line`. The collector
verifies the live firmware SHA against the ELF, saves task state, raw PC/SP pairs
and source symbols, and checks that Boot ID stayed unchanged. Capture continuous
logs separately with `mosaico.py iris logs`.

Rust caller chains require a diagnostic archive built with
`RUSTFLAGS='--cfg espidf_time64 -C force-frame-pointers=yes'` and
`cargo +esp build --release -p claw-cabi --features prod_logging --target riscv32imafc-esp-espidf -Z build-std=std,panic_abort -Z build-std-features=optimize_for_size`.
Compress it as `<diagnostic-prebuilt>/esp32s31/libclaw_cabi.a.zst` and configure
IDF with `-D CLAW_RUST_PREBUILT_DIR=<diagnostic-prebuilt>`. Preserve matching
ELF/BIN/MAP files; normal prebuilt archives may omit Rust frame pointers.

### Explicit ESP-Claw configuration reset

If existing legacy settings cannot be migrated, keep them until the operator
explicitly chooses to initialize ESP-Claw configuration. The board-only maintenance
RPC rejects any request without the exact confirmation payload:

```sh
python3 boards/espressif/esp_mosaico/mosaico.py iris rpc 0x434c 1 --payload reset-esp-claw-config
```

This clears only the `app` NVS namespace, commits and schedules a restart. It
leaves DATA, SYSTEM, `sysmeta` and other NVS namespaces untouched. If an unaccepted
image returns to Vibe Mode on that restart, use `iris run-app` to retry it. The
next successful ESP-Claw startup initializes schema 2 and confirms health.

### Fixed 16 MiB layout

| Partition | Address | Size |
|---|---|---|
| Partition table | `0x8000` | 4 KiB sector |
| `otadata` | `0x9000` | 8 KiB |
| `phy_init` | `0xB000` | 4 KiB |
| `sysmeta` | `0xC000` | 80 KiB |
| `vibe_mode` (`app/test`) | `0x20000` | 1792 KiB |
| `coredump` | `0x1E0000` | 128 KiB |
| `nvs` | `0x200000` | 64 KiB |
| `main_app` (`app/ota_0`) | `0x210000` | 6 MiB |
| `system` | `0x810000` | 3 MiB |
| `storage` (DATA) | `0xB10000` | 5056 KiB |

This is a single application slot with retained maintenance firmware, not dual
application A/B rollback. Vibe Mode recovery provides the maintenance path.
The onboard SPI NAND is not used. Panel brightness is fixed by DCS commands.
The product bootloader uses no log output to fit the fixed 24 KiB window with
this SDK. ROM logs remain separate from application Iris logs.
