# Audio module smoke firmware

This test runs the production Lua audio module and native mixer/capture hubs. Only board codec lookup and codec I/O are mocked; Lua receives ordinary `audio.open_output/open_input` handles, not raw codec pointers. Atomic counters track I/O across the hub tasks. The storage module reads the recorded WAV header through the same restricted filesystem API as production.

```sh
. "$IDF_PATH/export.sh"
ESP_BOARD_MANAGER_SKIP_GEN_CHECK=1 idf.py build
idf.py flash monitor
```

This firmware formats its test `storage` partition on boot; use a disposable test device/image. Codec and board-manager versions match the main firmware's validated codec ABI.

The board-manager preflight is skipped because this test provides its own codec lookup seam and does not initialize a physical board. `CONFIG_ESP_BOARD_DEV_AUDIO_CODEC_SUPPORT=y` compiles the production hubs. The target defaults to ESP32-S3. Select tests in the Unity menu to exercise device lifetime, invalid options, output/input, player ownership, analysis and WAV recording. Compilation alone does not execute these tests or validate a physical codec.
