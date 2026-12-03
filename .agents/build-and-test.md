# Build and Test

## Firmware

Export ESP-IDF, generate board manager files, then build from the app directory. Firmware changes must at least build the affected board configuration:

```bash
. $IDF_PATH/export.sh
cd application/edge_agent
idf.py bmgr -c ./boards -b esp32_S3_DevKitC_1
idf.py build
idf.py flash monitor
```

- Component test apps live under `components/**/test_apps/`.
- Lua scripts used only by tests live in the test app's `main/lua/`; Agent reference scripts live in `components/lua_modules/<module>/examples/` (see [lua-module-spec.md](spec/lua-module-spec.md)).

## Shared Component Test Apps

A component has one Unity test app, `test_apps/<name>_test/`, that builds unchanged for the linux target (real FreeRTOS POSIX port, NVS, esp_timer, ASan/UBSan on repository code) and for chips (real FATFS, timing and memory). Use one build directory per target:

```bash
. $IDF_PATH/export.sh
python3 tools/test_app/run_linux_tests.py              # build and run every shared test app on linux
python3 tools/test_app/run_linux_tests.py <app_dir>    # one app
cd <app_dir> && idf.py -B build_esp32s3 -DIDF_TARGET=esp32s3 build
pytest pytest_<name>.py::test_<name> --embedded-services esp,idf --target esp32s3 --port <port> --build-dir build_esp32s3
pytest pytest_<name>.py::test_<name>_linux --embedded-services idf --target linux --build-dir build_linux
```

- pytest needs `pytest-embedded-idf` and `pytest-embedded-serial-esp`. `run_linux_tests.py` needs neither, runs all cases in one process and also reports LeakSanitizer leaks.
- The app includes `tools/test_app/claw_test_app.cmake` before `project.cmake`, calls `claw_test_app_finalize()` after `project()`, registers `main` with `WHOLE_ARCHIVE`, and depends on the component under test through `path:` entries in `main/idf_component.yml`.
- `claw_test_runner` provides `app_main()` and empties `claw_test_runner_root()` before every case: the FAT `storage` partition from `tools/test_app/partitions.csv` on chips, `${TMPDIR:-/tmp}/claw_<project>` on linux (keep it under the 32-byte `claw_paths` root limit). IDF VFS does not intercept stdio on linux, so FATFS semantics are only exercised on chips.
- Lua module apps build their fixture with `tools/test_app/components/claw_test_lua`: it stages embedded scripts, points the runtime roots and `CLAW_PATH_DATA`/`CLAW_PATH_SYSTEM` at the runner root, and asserts job status and result fragments.
- Drivers only claim resources registered in the fixture's hardware registry: list them in `claw_test_lua_config_t.hw_resources`, using `CLAW_HW_SHARED` when one GPIO serves both TX and RX. `claw_test_lua_submit_code()` starts a job without waiting, for cases that contend with a running holder.
- Driver apps loop signals back on one GPIO through the GPIO matrix, so no jumper is needed: output peripherals (LEDC, RMT TX, MCPWM) only drive the pin and `tools/test_app/components/claw_test_probe` counts its edges with PCNT, or a C-side LEDC source feeds input peripherals. Scripts that need a jumper or a specific board belong in the module's `examples/`.
- Apps whose pytest lists only a chip target are skipped by `run_linux_tests.py`; this covers hardware drivers and the socket-based HTTP/MQTT modules, whose IDF `tcp_transport` overflows `fd_set` on linux. Incremental builds of apps that pull `esp_board_manager` need `ESP_BMGR_ASSIST_PREFLIGHT=0`.
- Cases must not depend on each other: reset probes and recreate fixtures at the start of each case, or define `claw_test_case_setup()`/`claw_test_case_teardown()` for per-case hooks; the runner owns Unity `setUp()`/`tearDown()`. Use `TEST_ASSERT` only in the test task; callbacks running in other tasks use `assert()`. Once a case has failed, every Unity assertion aborts, teardown included: release everything first and assert the collected errors last, which is why `claw_test_lua_end()` returns its error.
- Target-only sources, dependencies and defaults go behind `IDF_TARGET` in CMake or in `sdkconfig.defaults.<target>`.
- Every component in the app must declare its local dependencies in its own `idf_component.yml`.
- Code under test blocks only through FreeRTOS primitives; host `pthread` mutexes or condition variables deadlock the FreeRTOS linux port.
- The FreeRTOS linux port cannot pause a switched-out task thread, so busy equal-priority tasks briefly run in parallel and race unprotected kernel state. `claw_test_runner` pins linux test processes to one host CPU; a long-running service task under test also needs a priority other than the Lua job priority. Upstream: [esp-idf#19548](https://github.com/espressif/esp-idf/issues/19548).
- Replace SDK calls and inject faults with `-Wl,--wrap=<symbol>` in the app's `main/CMakeLists.txt`. Modules that reach board devices through `esp_board_manager` wrap `esp_board_manager_get_device_handle()` and return mock devices, as `audio_test` does for the codecs.
- SDKs without a linux build get a minimal stand-in under `tools/test_app/linux_components/`, and the depending component skips the managed package with `rules: - if: "target != linux"`. Cases that need the real SDK run on chips only.
- On linux, `display_service` builds its headless implementation from `headless/`, shared with the LVGL web simulator through `display_service_port.h`. `lvgl_test` and `display_test` therefore run on linux only; chip coverage needs a board with a panel.
- Chip defaults in `tools/test_app/sdkconfig.defaults.esp32s3` match the product boards: Newlib for the agent-framework archive, and octal PSRAM with XIP, so Lua workers may run on PSRAM stacks while flash is written.
- Components that call `claw_agent.h` are tested against `tools/test_app/components/claw_agent_double`, a scripted Session backend that replaces the API through `-Wl,--wrap` on every target. On linux `agent-framework` exports only the header: Rust std threads and locks cannot run under the FreeRTOS linux port.

## Firmware Version

Every application has one version, ESP-IDF's `PROJECT_VER` in `esp_app_desc_t.version`, set by [`tools/cmake/firmware_version.cmake`](../tools/cmake/firmware_version.cmake) before `project()`. Code reads it with `esp_app_get_description()->version`; do not add version macros or hard-code version strings.

| Priority | Source | Result |
| --- | --- | --- |
| 1 | `-DPROJECT_VER=X.Y.Z` | Used as given |
| 2 | `git describe --tags --match "v[0-9]*" --dirty --abbrev=8` | Leading `v` stripped, e.g. `0.2.0-3-g1a2b3c4d-dirty` |
| 3 | First line of the app's `version.txt` (not committed) | CMake warning |
| 4 | None of the above | `0.0.0-unknown` with a CMake warning |

- The result must match `X.Y.Z` with an optional `-` or `+` suffix and fit in 31 characters, otherwise CMake fails.
- Release tags are `vX.Y.Z` on the release commit. Tag the first commit of the next cycle `vX.Y.Z-dev` so development builds (`X.Y.Z-dev-N-g<hash>`) sort after the last release; a `-` suffix marks a prerelease.
- The version is fixed at configuration; CMake re-runs when HEAD moves, but adding a tag to the current commit needs `idf.py reconfigure`.

## Rust Agent Framework

Run `agent-framework/check.sh` and `agent-framework/harness.sh`; refresh public API snapshots with `agent-framework/update-public-api-snapshots.sh` when a public API changes.

## Application Host Tests

```bash
python3 application/edge_agent/components/app_config/test_host/run_tests.py
python3 application/edge_agent/components/http_server/test_host/run_tests.py
python3 application/edge_agent/main/test_host/run_tests.py
```

## Embedded Settings UI

`build` also regenerates the config schema types; `test:ui` runs the DOM tests against the build:

```bash
cd application/edge_agent/components/http_server/frontend_source
pnpm build
pnpm typecheck
pnpm test
pnpm test:ui
```

## Docs Site

Required validation after doc edits is listed in [docs.md](docs.md#validation):

```bash
cd docs
pnpm install
pnpm run generate-api-reference  # optional, needs doxygen; C API pages from public headers
pnpm build
pnpm dev
```

## Architecture Diagrams

Node.js 24, pnpm 11.5.0:

```bash
cd pages/architecture
corepack pnpm install --frozen-lockfile
corepack pnpm validate
corepack pnpm build
corepack pnpm dev
```
