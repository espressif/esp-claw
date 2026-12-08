# ESP-Claw Lua LVGL Web Simulator

This directory contains the Emscripten build for the ESP-Claw Lua LVGL
simulator. It intentionally keeps only simulator-specific source files in the
repository.

The simulator supports Lua LVGL and the `require("display")` screen APIs.
Display shares its Canvas-style drawing bindings and the `canvas2d` renderer
with the firmware: RGB565, single/double buffering, anti-aliased shapes,
gradients, polygons and paths, basic and DFN1 fonts, clipping, transforms,
and touch events. `drawImage` draws OffscreenCanvas sources; image frames are
not supported. RAW display and LVGL use exclusive screen sessions.

Runtime state is cleaned up when a script returns, fails, or stops. Switching
Apps or resolution discards pending refreshes. Browser audio does not provide
`audio.open_output()`; Apps with optional sound can run silently.

## Lua environment

Scripts see the firmware language environment: Lua `5.5.1` with 32-bit integers
and floats, the firmware standard library from `claw_lua_runtime`, and its JSON
and `storage` modules. Chunks load as text with `@path` names, and `package.path` holds only
the entry script's directory.

File access follows the firmware path policy: `/system` is read-only;
`/storage`, `/apps`, `/app`, `/uploads`, `/tmp` and `/ramfs` are writable;
other paths are denied. `os.tmpname` creates its files under `/ramfs`, as on
the device. A run's Lua heap and native buffers share the 4 MiB
job budget of PSRAM boards, and allocations beyond it fail with
`not enough memory`. `os.exit` ends the run, and a non-zero status is reported
as an error.

Stopping a run raises `execution cancelled` from module waits and Lua instruction checks. The page uses the stop state to report a normal user stop.

Cooperative IPC workers run in the run's single Lua state, so they share its
budget and `os.exit` in a worker ends the whole run.

## Hardware mocks

These APIs return simulated data and do not access physical devices:

- `imu.new({ device = "imu_sensor" })` opens a named mock board sensor.
- `imu.new({ chip = "bmi270", bus = bus })` opens a mock external sensor;
  `icm42670` and `mpu6050` are also accepted. Use a bus from `i2c.new(...)`
  or `i2c.borrow(port)`. Optional `address`, `int_gpio`, and `sdo_gpio` fields
  do not configure hardware.
- IMU handles provide `read()`, `read_temperature()`, `read_int_status()`,
  `name()`, and `close()`. Reads return simulated acceleration
  (16384 LSB/g), zero gyro, browser elapsed microseconds in `sens_time`,
  and zero status/temperature. The page provides a tilt joystick (mouse, touch and arrow keys; release to center), shake, flip and reset controls. Read and name calls fail after closing.
- `button.on(handle, event, callback)` accepts a subscription, but no physical
  button events are generated. `button.dispatch()` returns zero, and
  `button.get_key_level(handle)` returns the inactive level.

Hardware mocks do not validate board wiring, detect resource conflicts, or
model sensor-specific ranges and timing. Validate hardware behavior on a board.

## Audio and bitmap rendering

`audio.open_output`, `audio.player` and `audio.sample_player` use browser audio.
Click Run to unlock playback. File playback, PCM writes and a started sample player
exclusively own the output; close players before closing their output.
Sample playback supports voice handles, rate, delay, duration and envelopes.
The browser compressor approximates limiting; hardware underrun and timing counters
are unavailable. Remote streams retain the local proxy at port 8092; use the runtime's
`?stream=direct` option to bypass it.

`screen:blit` supports RGB565, RGB888 and BGR888.

## Validation

The cooperative Lua scheduler models job inboxes, progress, terminal watches,
soft cancellation, byte rings and LVGL readiness. Run
`lua tools/lua_lvgl_web_sim/tests/ipc_contract.lua` from the repository root
with Lua 5.4 or later. Upload the same test as a script to exercise the
compiled browser runtime. Use device benchmarks for allocation counts and latency.

Upload `tests/environment_contract.lua` and check `ENVIRONMENT_CONTRACT_OK`.
Upload `tests/display_contract.lua` and check `DISPLAY_CONTRACT_OK`.
Upload `tests/display_font_contract.lua` and check `DISPLAY_FONT_CONTRACT_OK`.
Run `pnpm test` in `pages/simulator` for bootstrap and audio lifecycle checks.

Third-party dependencies are fetched into the CMake build directory:

- LVGL `v9.5.0`
- Lua `5.5.1`

## Build

From an Emscripten environment:

```bash
emcmake cmake -S tools/lua_lvgl_web_sim -B build/lua_lvgl_web_sim -G Ninja -DCMAKE_BUILD_TYPE=Release
embuilder build sdl2
emmake ninja -C build/lua_lvgl_web_sim esp_claw_sim esp_claw_sim_release
```

The normal simulator page uses `esp_claw_sim.html`, `esp_claw_sim.js`,
`esp_claw_sim.wasm`, and `esp_claw_sim.data`. The release target produces a
single-file HTML build.

## Runtime Assets

The simulator-specific runtime files live in:

- `sim/` for the C/JS runtime bridge and Lua shims
- `sim/compat/` for ESP/Lua compatibility headers
- `sim_assets/` for preloaded simulator assets such as fonts
- `tools/` for local helper scripts such as the stream proxy
