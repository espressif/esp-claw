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

- Component test apps live under `components/lua_modules/*/test_apps/`.
- Lua module tests live under `components/lua_modules/<module>/test/` with descriptive names such as `json_roundtrip.lua`.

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

## Component Configuration

```bash
python3 application/edge_agent/components/app_config/test_host/run_tests.py
python3 application/edge_agent/components/http_server/test_host/run_tests.py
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
