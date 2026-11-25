# Agents.md

This file provides guidance to agents when working with code in this repository.

## Project Overview

ESP-Claw is an ESP-IDF firmware project for running an AI agent framework on Espressif IoT devices. The main application is `application/edge_agent/`; the Rust Agent runtime lives under `agent-framework/`, and reusable firmware components live under `components/`. The repo also contains board definitions, build-time FATFS content, documentation, and the embedded device settings UI.

## Development Commands

Export ESP-IDF before firmware work:

```bash
. $IDF_PATH/export.sh
```

Generate board manager files and build from the app directory:

```bash
cd application/edge_agent
idf.py bmgr -c ./boards -b esp32_S3_DevKitC_1
idf.py build
idf.py flash monitor
```

Docs site:

```bash
cd docs
pnpm install
pnpm run generate-api-reference  # optional, needs doxygen; C API pages from public headers
pnpm build
pnpm dev
```

Local architecture diagrams (Node.js 24, pnpm 11.5.0):

```bash
cd pages/architecture
corepack pnpm install --frozen-lockfile
corepack pnpm validate
corepack pnpm build
corepack pnpm dev
```

The LikeC4 viewer runs at `http://127.0.0.1:5175`; `corepack pnpm preview` serves the static build at the address printed in its startup log. Source models live in `pages/architecture/model/`, view definitions in `pages/architecture/views/`, and shared element kinds in `pages/architecture/specification.c4`. Keep these models synchronized when changing service ownership, module boundaries, message/event flow, or storage layout. Source metadata is relative to the repository root.

`model/components.c4` defines reusable component ownership; `runtime.c4`, `storage.c4`, and `build.c4` describe interactions, persistence, and build artifacts. Define each component once and reuse it across views. Containment denotes source ownership; call, callback, lifecycle, and storage relations are not CMake dependencies. Check that source metadata paths exist, then validate and build the architecture project after model edits.

Keep `index` as the five-role main flow, with `navigateTo` links to focused detail views. Use short view-local titles/descriptions while retaining full source metadata in the shared model. Put action names on arrows, keep ordinary request flows brief, and separate lifecycle, acceptance/cancellation, storage and source ownership from the main flow. Use sequence layout for call/return protocols and inspect rendered diagrams after layout changes.

`pages/architecture/` is the single maintained LikeC4 project for the current whole-system architecture and implemented EventRouter refactor. Its `README.md` lists the focused views and implementation boundaries; do not maintain a second copy of these models. Label any future proposals explicitly, and point `metadata.source` to existing repository-relative files.

Embedded settings UI:

```bash
cd application/edge_agent/components/http_server/frontend_source
pnpm build
pnpm typecheck
```

## High-Level Architecture

### Boot and Runtime Flow

The main entry point is `application/edge_agent/main/main.c`.

### Core Data Flow

1. IM channels, scheduler jobs, Lua scripts, startup hooks, or CLI commands publish events or submit requests.
2. `claw_event_router` matches events against the DATA root's `router_rules/router_rules.json` and executes `agent_input`, `im_send`, `run_script`, `emit_event`, or `drop` actions with bounded concurrency across trusted Session keys. Lua scripts compose typed module APIs.
3. The native `agent_host` owns numeric Rust Session streams through `claw_agent.h`. The Rust Agent builds context, calls the LLM, executes four firmware Lua tools plus its internal tools, and persists state; the application bridge converts borrowed service events into router events.
4. Outbound messages call the unified IM Gateway, which selects a private platform backend by `channel + chat_id`.

## Key Subsystems

- **Composition root** (`application/edge_agent/main/`): `main.c` boots the board, config and HTTP entry; `app_runtime.c` resolves storage paths, creates/starts/stops every native service in dependency order and binds live settings; `app_bridges.c` connects Agent, Router, IM and scheduler callbacks; `app_lua_modules.c` installs Lua modules; `app_cli.c` and `app_ui.c` wire the console and System UI. There is no shared application-shell component; other applications (for example `application/mcp_server_point/`) compose only the objects they need.
- **Agent core** (`agent-framework/crates/claw-agent/`, `claw-core/`, `claw-api/`, and `claw-cabi/`): request queue, context building, LLM backend runtime, tool-call loop, media inference, interrupts, context persistence, and response delivery.
- **Event router** (`components/lua_modules/lua_module_router/`): declarative event routing and actions backed by router rules in FATFS.
- **Lua runtime** (`components/runtime/claw_lua_runtime/`): bounded jobs, trusted host context, cancellation, structured results and result files.
- **Console** (`components/ui/claw_console/`): REPL engine only. Each component owns its commands (`agent_host_console`, `claw_lua_console`, `claw_hw_registry_console`, `claw_scheduler_console`, `claw_event_router_console`); `application/edge_agent/main/app_cli.c` composes them.
- **Native services** (`components/lua_modules/*/src/`): IM, scheduler, router, time sync and MCP server implementations belong to their Lua module. The application owns persistent service instances created through each module's service object (`claw_im_host`, `claw_*_service`, `claw_event_router`) with explicit configs (`XXX_DEFAULT_CONFIG()` plus paths resolved by `app_runtime.c`); Lua bindings borrow their handles. `components/runtime/agent_host/` owns device Session streams and reply routes; shared components use the responsibility directories defined in [design.md](.agents/design.md).
- **Memory** (`agent-framework/crates/claw-memory/`): append-only transcripts, profile documents, long-term facts, persistence, and context compaction seams.
- **Skills** (`agent-framework/crates/claw-skill/`, component `skills/` directories): one Rust registry owns discovery, document activation and DATA package publication/removal. Agent, CLI and Lua share it through the C ABI; there is no C registry or persistent loaded-skill state.
- **Apps** (`components/runtime/app_registry/`, SYSTEM/DATA `apps/` directories): standalone Lua App packages consumed by the System UI Launcher.
- **Lua modules** (`components/lua_modules/`): Lua drivers and higher-level modules for hardware, media, HTTP server, storage, threading, JSON, board manager, Agent, IM, search and native service calls.
- **Board manager** (`application/edge_agent/boards/`): board metadata, peripheral YAML, board setup code, board defaults, optional local components, and optional board FATFS overlays.
- **FATFS images** (`application/edge_agent/fatfs_image/`): build-time source trees for the read-only SYSTEM image and writable DATA seed image.
- **HTTP config service** (`application/edge_agent/components/http_server/`): local device configuration server and embedded frontend.

### Runtime Path Rules

The firmware uses two logical filesystem roots, configured at boot through `claw_paths`:

- `CLAW_PATH_SYSTEM` is mounted at `/system`. It is read-only and contains firmware-baked skills, App packages, built-in Lua modules, Lua docs/tests, board image overlays, and `.recovery` seed files.
- `CLAW_PATH_DATA` is the writable storage root. It is `/fatfs` when flash storage is used, or the board-manager SD card mount point when an SD card is available.
- Never hard-code `/fatfs` for writable paths in reusable code or docs. Use `claw_paths_join(CLAW_PATH_DATA, ...)` in C and `storage.get_root_dir()` plus `storage.join_path(...)` in Lua.
- Firmware-baked skill scripts must be referenced with `{CUR_SKILL_DIR}/scripts/...` inside `SKILL.md`; do not write fixed `/fatfs/skills/...` paths.
- Runtime-installed/user skills live under the DATA root's `skills/`. Firmware-baked skills live under `/system/skills/`; the skill registry scans both, with DATA skills taking priority when ids conflict.
- Runtime Apps live under the DATA root's `apps/`. Firmware-baked Apps live under `/system/apps/`; Apps and Skills must not own or reference each other's files.
- Router rules, scheduler rules, memory, sessions, inbox, and user-generated files live under DATA. Recovery defaults are stored under `/system/.recovery` and copied into DATA only when missing.
- Built-in Lua libraries are staged under `/system/scripts/builtin/lib`; generated Lua module docs/tests are bundled into the `builtin_lua_modules` skill and should be accessed via that skill's `{CUR_SKILL_DIR}` paths.
- Board-specific `boards/<vendor>/<board>/fatfs_image/` content overlays the SYSTEM image at build time. Board image content does not target DATA and hidden board folders are not considered.
- Lua module `components/lua_modules/<module>/fs_image/` content is also overlaid onto the SYSTEM image (see the Lua module spec). For example, IR JSON protocols (codesets) ship in `/system/ir/protocols.jsonl`, and user `<id>.json` files in the DATA root's `ir/protocols/` take priority.

## Project-Specific Notes

- Architecture constraints: [`design.md`](.agents/design.md)
- docs guide: [`docs.md`](.agents/docs.md)
- Common gotchas: [`gotchas.md`](.agents/gotchas.md)
- Specs and package contracts:
  - Lua module spec: [lua-module-spec.md](.agents/spec/lua-module-spec.md)
  - Skill package spec shared with the device Agent: [skill-package-spec.md](components/build_support/skill_builder/skills/skill_creator/references/skill-package-spec.md)
  - Component Skill build rules: [COMPONENT_SKILL_BUILD.md](components/build_support/skill_builder/COMPONENT_SKILL_BUILD.md)
  - App package spec shared with the device Agent: [app-package-spec.md](components/lua_modules/lua_module_app/skills/app_creator/references/app-package-spec.md)
- Coding Style: [c.md](.agents/coding_styles/c.md)
- Coding Style: [rust.md](.agents/coding_styles/rust.md)

## General Engineering Rules

- Use modular design. Each module should have clear responsibilities, ownership, and boundaries.
- Keep source files under 1500 lines where practical; split files by responsibility when they grow beyond that.
- Keep functions focused and reviewable; split large functions instead of adding deeply nested branches.
- Avoid magic numbers and magic strings. Use named constants, enums, macros, Kconfig options, or shared config keys.
- Prefer explicit ownership and explicit data flow over hidden global state.
- Keep public headers small and avoid exposing private implementation details.
- Avoid circular dependencies between components and modules.
- Check return values, handle allocation failures, and clean up partially initialized resources.
- Protect shared mutable state with documented ownership or synchronization.

## Code Style

- Implement the module in ESP-IDF using C-style object-oriented design, not C++.
- Represent each module as an object with an opaque handle: typedef struct xxx_t *xxx_handle_t.
- The header should expose only the handle, config, events, callbacks, and public APIs.
- Define struct xxx_t only in the .c file to store object state and resources.
- Use ESP-IDF-style APIs: xxx_create/delete/start/stop/read/write/set/get.
- Use xxx_handle_t handle as the first parameter of object methods.
- Prefer esp_err_t as the return type for public APIs.
- Use const xxx_config_t *config as create input and xxx_handle_t *ret_handle as output.
- Resources must be allocated in create and fully released in delete.
- Internal resources may include memory, GPIO, I2C, SPI, timers, tasks, queues, and mutexes.
- Protect shared state with mutexes or semaphores when accessed by multiple tasks.
- Register callbacks with xxx_register_cb(), using handle, event, and user_ctx.
- For polymorphism, use an xxx_ops_t function pointer table and put base struct as the first member.

## Memory Allocation and Release

- All runtime states must belong to a certain object instance.
- Avoid creating local variables larger than 128 bytes on task stacks;
- Pre-allocated buffers, memory pools or ring buffers should be used in high-frequency scenarios.

## Testing

## Rust Core

- use agent-framework/check.sh + harness.sh + update-public-api-snapshots.sh to test the Rust workspace

## C & Integration

- Firmware changes should at minimum run `idf.py build` for the affected board configuration after exporting ESP-IDF and generating board manager config.
- Component test apps live under `components/lua_modules/*/test_apps/`.
- Lua module tests live beside modules under `components/lua_modules/<module>/test/` with descriptive names such as `json_roundtrip.lua`.
- Embedded frontend changes should run `cd application/edge_agent/components/http_server/frontend_source && pnpm build` and `pnpm typecheck`.

## Component Configuration Checks

- Component schemas: `components/**/*_settings.def` (files are named `<component>_settings.def`); catalogue: `application/edge_agent/components/app_config/app_config_catalog.c`.
- Generate WebUI types: `python3 application/edge_agent/components/app_config/tools/generate_frontend_schema.py`.
- Configuration regression: `python3 application/edge_agent/components/app_config/test_host/run_tests.py`.
- HTTP JSON regression: `python3 application/edge_agent/components/http_server/test_host/run_tests.py`.
- Config writes return an operation ID; report saved/active revisions and failures separately. Lua modules are selected only by build-time Kconfig; every compiled module is installed.

## Common File Locations

- App entry point: `application/edge_agent/main/main.c`
- Native service composition and lifecycle: `application/edge_agent/main/app_runtime.c` (admission via `components/foundation/claw_utils/include/claw_lifecycle.h`)
- Lua module registry: `components/runtime/claw_lua_runtime/include/claw_lua_module_registry.h`; both stateless and service-bound modules are installed in `application/edge_agent/main/app_lua_modules.c`
- App config schema/storage: `application/edge_agent/components/app_config/`
- Board definitions: `application/edge_agent/boards/`

## AGENTS.md Best-Practice Notes

Use this file as a compact router, not an encyclopedia.

- Keep instructions specific to this repository and this documentation workflow.
- Prefer exact file paths and commands over broad principles.
- Point agents to the right source files instead of duplicating long architecture explanations here.
- Document boundaries and exceptions explicitly, especially when "do not create a page by default" is the expected behavior.
- Update this guide when the docs workflow changes; stale agent docs are worse than missing prose.
