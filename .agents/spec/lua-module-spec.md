# Lua Module Component Spec

This document defines the source layout and authoring rules for components under `components/lua_modules/`.

The board selected by Board Manager may also provide private modules in its `components/` directory. Directories named
`lua_module_*` or `lua_driver_*` there are automatically added to the Edge Agent build, regardless of whether the board
comes from the repository, a managed component, or a custom board search path.

Two naming conventions exist:

- `lua_driver_xx` — low-level hardware peripheral drivers (ADC, GPIO, I2C, LEDC, MCPWM, RMT, Touch, UART).
- `lua_module_xx` — higher-level modules (display, storage, system, etc.).

## Directory Layout

`lua_driver_xx` components use the same layout with `lua_driver_xx.c/.h` sources:

```text
lua_module_xx/
├── CMakeLists.txt        # required
├── README.md             # required
├── skills/               # optional
│   └── skill_id/
│       ├── SKILL.md
│       └── scripts/
│           └── foo.lua
├── examples/             # optional
│   └── xxx.lua
├── test_apps/            # optional
│   └── xx_test/
├── lib/                  # optional
│   ├── lib_xx.md
│   └── lib_xx.lua
├── fs_image/             # optional
│   └── xx/
│       └── data.json
└── src/                  # optional
    ├── lua_module_xx.c
    └── lua_module_xx.h
```

Do not add new top-level source directories without updating this spec and the build tooling.

## README.md Rules

`README.md` is the required module document and its only readers are LLMs: it is synced into the firmware for the on-device Agent and served to MCP clients through `lua.reference` and `app.reference`. It is the module's Lua API reference. Module discovery, not bundled documentation, is authoritative for availability.

It must describe:

- What the module does.
- Which Lua APIs or reusable Lua libraries it provides.
- How to call those APIs.
- Arguments, return values, error behavior, cancellation, and cleanup requirements.
- Hardware resource ownership, resource limits, blocking behavior, and concurrency limits when relevant.

Layout: Agents read the first 60 lines to choose a function, then locate details with `grep -n`. So the
title is followed by one sentence on what the module does and an `## API` section that lists every
function with its signature and a one-line purpose. Details, examples and constraints follow in `##`
sections named after the function or topic. Query functions should name their returned table fields
and enum values in the top summary or immediately following notes so callers do not guess field names.

Rules:

- Document only APIs and libraries that actually exist.
- Do not describe planned or unimplemented functions.
- Keep examples short and directly runnable when possible.
- For hardware modules, include close/deinit requirements and safe GPIO guidance.
- Describe what a caller observes, not how the firmware is built. Kconfig options, native C APIs, task and memory placement, source-tree layout, licenses, test or verification commands, benchmark procedures and results, and change history do not belong here. Put native services and build configuration in `src/native.md`, option details in the Kconfig help, and measurements in a separate document next to the README.
- When a capability depends on the firmware build, say that it may be absent and how the call reports it, without naming the option.

## examples Directory

`examples/` is optional. It stores model-readable reference scripts that show an Agent how to use the module: recommended call sequences, argument handling and cleanup.

Add an example when the README snippets cannot show the intended use on their own: multi-step workflows, resource lifecycles, hardware setup, or error handling across calls. Do not add one that only repeats a README snippet.

Rules:

- Examples must run as `lua_exec` jobs on supported hardware.
- Take board-specific values such as pins, ports and addresses from `args`, with safe defaults stated in the header comment.
- Hardware examples must include cleanup logic and release opened resources.
- Report failure instead of printing and returning normally: raise with `error()` or `assert()`, or return `nil, err` where the README asks to pass structured errors back.
- When the module's test app can provide what an example needs, the test app embeds and runs it.
- Strictly separate examples from tests: `examples/` is exclusively for LLM-readable usage references. All unit tests, contract tests, smoke tests, regression suites, benchmarks, hardware bring-up checks, and jumper/optical loopback scripts MUST live under `test_apps/<name>_test/main/lua/`, even if they require specific hardware or manual execution.
- Never name an example `test_*`, `*_test.lua`, `*_smoke.lua`, `*_loopback.lua`, or `*_benchmark.lua`, and never put test-runner boilerplate (`assert_true`, `rejects()`, `SKIP`/`PASS` banners, or assertions on internal error text/cache hit ratios) inside `examples/`.

## test_apps Directory

`test_apps/` is optional. Each subdirectory is a Unity test app on the shared test app layer described in [build-and-test.md](../build-and-test.md).

Rules:

- Lua scripts used only by tests live inside the test app, for example `test_apps/xx_test/main/lua/`, and are embedded with `EMBED_TXTFILES`; they are never synced into the firmware.
- Run Lua cases through `claw_test_lua`. Embed shipped Lua (`lib/`, `examples/`, skill scripts) from the module directory instead of copying it.
- Assert inside the script instead of printing results.

## lib Directory

`lib/` is optional. It stores reusable Lua libraries.

Rules:

- Files under `lib/abc.lua` are implementation libraries, not model-facing reading material.
- Public library functions must be documented in `lib/abc.md`.

## fs_image Directory

`fs_image/` is optional. It stores read-only data files the module loads at runtime, such as `lua_module_ir`'s IR codesets.

Rules:

- The tree is overlaid onto the root of the read-only SYSTEM image (`/system`). Put files under a module-owned subdirectory, e.g. `fs_image/ir/protocols.jsonl` -> `/system/ir/protocols.jsonl`. The image uses 4 KB clusters, so bundle many small records into one file.
- Code locates the files with `claw_paths_join(CLAW_PATH_SYSTEM, ...)`. User-writable counterparts live under the same relative path in DATA (`claw_paths_join(CLAW_PATH_DATA, ...)`), and the module decides precedence.
- Do not put Lua scripts, docs, or skills here; use `lib/`, `examples/`, `README.md`, and `skills/`.

## src Directory

`src/` is optional. Use it for C implementation files and C headers related to this Lua module.

Rules:

- C bindings must register only the Lua APIs documented in `README.md`.
- C-backed modules export one `claw_lua_module_desc_t` from their header. Stateless modules use `CLAW_LUA_MODULE_DEFINE`; modules needing a service handle document the context the application must pass when adding the descriptor.
- Blocking waits and sleeps on the Lua job task must use `claw_lua_wait.h` (`claw_lua_sleep_ms`/`claw_lua_sleep_until`, `claw_lua_wait_one`/`claw_lua_wait_any`, `claw_lua_event_queue`) instead of raw `vTaskDelay`/`xQueueReceive`/`xSemaphoreTake` polling loops. Modules that feed an event queue from hardware ISRs or background tasks must quiesce the producer before deleting the queue (for example by attaching a LIFO `claw_lua_guard_t` after queue creation).
- C code must avoid dangling pointers and must clearly define resource ownership.
- Before a critical operation such as a restart, storage format, or app removal, validate arguments and read-only restrictions. Push a table of the actual operation parameters without credentials, call `claw_lua_runtime_require_approval(L, "module.function")`, and return any nonzero result immediately.
- Hold no locks or service leases while waiting. Recheck mutable preconditions before performing the approved operation once. Extend existing tests to verify the displayed arguments, single execution, and absence of side effects on denial, cancellation, or timeout. See the [runtime approval policy](../../components/runtime/claw_lua_runtime/README.md#critical-operations).
- Critical error paths should have concise log entries.
- Developer documentation for native services, their C API and build configuration lives in `src/native.md` (or `src/native_<part>.md` for several services). It is not synced into the firmware.

## CMakeLists.txt Rules

`CMakeLists.txt` must define the module component.

Rules:

- Pure Lua modules may use an empty `idf_component_register()`.
- C-backed modules must list their source files and include directories.

## Registration and Configuration

- A shared module needs its installer entry in `application/edge_agent/main/app_lua_modules.c`, its build dependency, and a Kconfig option where optional.
- Modules are selected only by build-time Kconfig, and every compiled module is installed at boot. Settings saved for a module that is not compiled (for example search or HTTP) stay inactive.
- Native service switches (`telegram_enabled`, `qq_enabled`, `feishu_enabled`, `wechat_enabled`, scheduler, time sync, MCP) are separate runtime settings applied by the component configuration coordinator without a restart.
- Skills load documentation; they neither enable modules nor grant permissions.

## Board-Local Modules

Board-local modules live under `<selected-board-path>/components/` and follow the same layout and resource sync rules as
shared modules. Their component names must not conflict with a shared component under `components/lua_modules/`.

A pure Lua board component needs no additional declaration. A stateless C-backed module that should be installed into
the Lua runtime provides `claw_lua_module.cmake` beside its `CMakeLists.txt`:

```cmake
set(CLAW_LUA_MODULE_DESCRIPTOR lua_module_example_desc)
set(CLAW_LUA_MODULE_KIND STATELESS)
```

The descriptor must have external linkage and the component must link everything required by its install callback.
Modules that borrow application services or settings are not eligible for automatic registration; add those explicitly
in the application composition root with the required context.

## Sync Output Rules

The build system may collect managed Lua module resources into the application filesystem image.

Expected output mapping:

- `README.md` -> `<component_name>.md` in the Lua module documentation output directory.
- `examples/foo.lua` -> `scripts/builtin/examples/foo.lua` in the generated `builtin_lua_modules` skill.
- `lib/foo.lua` -> `lib/foo.lua` in the builtin Lua output directory.
- `lib/foo.md` -> `lib/foo.md` in the builtin Lua output directory.
- `fs_image/foo/bar` -> `foo/bar` in the SYSTEM image staging root, when the application passes `SYSTEM_OUTPUT_DIR` to `lua_module_builder_configure_builtin_lua_sync()`.

Rules:

- `README.md` sync applies to components named `lua_module_*` or `lua_driver_*`.
- `lib/` and `examples/` sync preserve each file's relative path inside that category.
- `fs_image/` sync skips hidden entries. A path provided by two components, or one that collides with an application or board SYSTEM file, fails the build.
- Every synced `lib/*.lua` file must have a same-name markdown doc at `lib/*.md`.
- Synced `lib/*.lua` files lose indentation, comments and repeated blanks; line numbers stay intact, so keep comments in the source and put usage in the `.md` doc.
- Root-level `.lua` files are not managed sync outputs.

The exact output roots are application-specific.

## Naming And Conflict Rules

- Lua module directories must be named `lua_module_xx` or `lua_driver_xx`.
- Synced script and library output paths must be globally unique.
- A module must not maintain flat root-level `.lua` files.
