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
