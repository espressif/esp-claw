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

- Component and application test apps live under `components/**/test_apps/` and `application/**/test_apps/`.
- Lua scripts used only by tests live in the test app's `main/lua/`; Agent reference scripts live in `components/lua_modules/<module>/examples/` (see [lua-module-spec.md](spec/lua-module-spec.md)).

## Shared Component Test Apps

A component has one Unity test app, `test_apps/<name>_test/`, that builds unchanged for the linux target (ASan/UBSan on repository code, LeakSanitizer for the process) and for chips. Use one build directory per target:

```bash
. $IDF_PATH/export.sh
python3 tools/test_app/run_linux_tests.py              # build and run every shared test app on linux
python3 tools/test_app/run_linux_tests.py <app_dir>    # one app
cd <app_dir> && idf.py -B build_esp32s3 -DIDF_TARGET=esp32s3 build
pytest pytest_<name>.py::test_<name> --embedded-services esp,idf --target esp32s3 --port <port> --build-dir build_esp32s3
pytest pytest_<name>.py::test_<name>_linux --embedded-services idf --target linux --build-dir build_linux
```

- pytest needs `pytest-embedded-idf` and `pytest-embedded-serial-esp`; `run_linux_tests.py` needs neither and skips apps whose pytest lists only chip targets.
- The app includes `tools/test_app/claw_test_app.cmake` before `project.cmake`, calls `claw_test_app_finalize()` after `project()`, registers `main` with `WHOLE_ARCHIVE`, and depends on the component under test through `path:` entries in `main/idf_component.yml`. Every component in the app declares its own local dependencies.
- `claw_test_runner` provides `app_main()` and empties `claw_test_runner_root()` before every case: the FAT `storage` partition on chips, `${TMPDIR:-/tmp}/claw_<project>` on linux (within the 32-byte `claw_paths` root limit). FATFS semantics are only exercised on chips.
- Lua module apps use `tools/test_app/components/claw_test_lua`: it stages embedded scripts, points `CLAW_PATH_DATA`/`CLAW_PATH_SYSTEM` at the runner root and asserts job results. Drivers claim only resources listed in `claw_test_lua_config_t.hw_resources`; use `CLAW_HW_SHARED` when one case drives and samples the same GPIO.
- Driver apps loop signals back on one GPIO through the GPIO matrix: the script that drives an output peripheral samples the same pin with the Lua `pcnt` or RMT RX driver. Scripts that need a jumper, loopback wiring, or a specific board belong in the module's `test_apps/<name>_test/main/lua/` directory, never in `examples/`.
- Cases are independent: recreate fixtures in each case or in `claw_test_case_setup()`/`claw_test_case_teardown()`; the runner owns Unity `setUp()`/`tearDown()`. Use `TEST_ASSERT` only in the test task and `assert()` in other tasks. After a failure every Unity assertion aborts, so release resources before asserting collected errors.
- Put target-only sources, dependencies and defaults behind `IDF_TARGET` in CMake or in `sdkconfig.defaults.<target>`. Chip defaults in `tools/test_app/sdkconfig.defaults.esp32s3` match the product boards (Newlib, octal PSRAM with XIP).
- Replace SDK calls and inject faults with `-Wl,--wrap=<symbol>` in `main/CMakeLists.txt`; board devices are mocked by wrapping `esp_board_manager_get_device_handle()`, as in `audio_test`.
- A component whose SDK has no linux build skips it with `rules: - if: "target != linux"` and compiles its own stand-in, such as `lua_module_image/linux/` and `lua_module_lvgl/headless/`. `tools/test_app/linux_components/` only fills IDF components the linux target lacks (`esp_psram` for `espressif/lua`, `app_update` for `espressif/mcp-c-sdk`).
- Components that call `claw_agent.h` use `agent-framework/test_support/claw_agent_double` as a `path:` dependency; on linux `agent-framework` exports only the header.
- linux target constraints:
  - Code under test blocks only through FreeRTOS primitives; host `pthread` locks and Rust std threads deadlock the FreeRTOS linux port.
  - Busy equal-priority tasks can briefly run in parallel ([esp-idf#19548](https://github.com/espressif/esp-idf/issues/19548)). `claw_test_runner` pins the process to one CPU; long-running service tasks under test need a priority other than the Lua job priority.
  - IDF `tcp_transport` overflows `fd_set`, so HTTP and MQTT apps run on chips only. `lvgl_test`, `display_test`, `im_platform_test`, `mcp_linux_test`, and `mcp_server_linux_test` run on linux only (chips either need external panels or use separate chip integration apps `mcp_test`/`mcp_server_test`).
- Incremental builds of apps that pull `esp_board_manager` need `ESP_BMGR_ASSIST_PREFLIGHT=0`.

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

## Agent Evaluation

Score Agent behavior on a running `edge_agent` device with rule-based tasks in `tools/agent_eval/tasks/`; see [tools/agent_eval/README.md](../tools/agent_eval/README.md):

```bash
python3 tools/agent_eval/run.py --device http://<device-ip> [--only <id|category>] [--repeat 3]
```

## Host Tests

Host-only checks live in `agent-framework/crates/claw-cabi/test_host`. The protocol suites for `lua_module_im`, `lua_module_mcp_client`, and `lua_module_mcp_server` run under `tools/test_app/run_linux_tests.py` (`im_platform_test`, `mcp_linux_test`, `mcp_server_linux_test`).

```bash
python3 agent-framework/crates/claw-cabi/test_host/check_lua_abi.py
python3 tools/test_app/run_linux_tests.py components/lua_modules/lua_module_im/test_apps/im_platform_test
python3 tools/test_app/run_linux_tests.py components/lua_modules/lua_module_mcp_client/test_apps/mcp_linux_test
python3 tools/test_app/run_linux_tests.py components/lua_modules/lua_module_mcp_server/test_apps/mcp_server_linux_test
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
