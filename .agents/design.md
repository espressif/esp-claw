# Design Constraints

These rules govern architectural decisions in ESP-Claw. When adding a feature or fixing a bug, prefer paths that respect these boundaries.

## Keep the agent loop small

`agent-framework/crates/claw-core/` is the critical runtime path: it builds iteration context, calls the LLM backend, executes tools, persists context, handles interrupts, and emits responses. Changes under `agent-framework/crates/claw-core/` should be narrow and justified.

If a behavior can live in a native service, Lua module, skill, router rule, board overlay, or context provider, keep it out of the core loop.

## Extend through Lua modules and skills

Typed Lua APIs live under `components/lua_modules/`. Each module exports a `claw_lua_module_desc_t`; the application adds descriptors with their service context to a boot-time `claw_lua_module_registry` and installs every compiled module once. Persistent connections and state belong to native service instances, injected by the application. Do not reintroduce a generic business RPC registry or per-function model tools.

Skills are user-facing instructions and assets. Built-in skill sources live under component `skills/` directories and are synced into the read-only SYSTEM image at build time. Prefer skills for model know-how and workflows; prefer Lua modules over native services for callable firmware functions.

Standalone Lua Apps are separate from Skills. Built-in Apps live under the application or board SYSTEM image's `apps/` directory, runtime Apps live under the DATA root's `apps/` directory, and the System UI Launcher consumes the independent App registry.

## Keep Lua modules modular

Lua drivers and modules live under `components/lua_modules/`. Stateless and service-bound modules are declared in the application's composition root, `application/edge_agent/main/app_lua_modules.c`. Hardware-specific modules should stay guarded by the existing Kconfig and board capability checks.

Do not add board-specific assumptions to generic Lua modules. Put board-specific setup in the board directory or in the board manager data.

## Respect filesystem layering

Shared build-time FATFS defaults live in `application/edge_agent/fatfs_image/` with one subdirectory per partition. The SYSTEM source tree (`fatfs_image/system/`) is staged into `build/system_fs_image/`, then the selected board's `fatfs_image/` overlay is copied into that SYSTEM staging directory if present. Component skills and built-in Lua scripts/docs are then synced into the SYSTEM staging directory. Board overlay content does not target writable DATA storage, and hidden board folders are not considered.

The writable DATA root is selected at boot: `/fatfs` for flash storage, or the board-manager SD card mount point when an SD card is available. Runtime code must resolve writable paths through `claw_paths` in C or the Lua `storage` module instead of hard-coding `/fatfs`.

Edit source FATFS content or board overlays, not generated staged output.

## Implementation ownership

Business-specific native services live in their Lua module `src/` directories.
The application owns persistent handles; module visibility never owns service
lifetime. A replaceable service exposes one owner object beside its core
(`claw_im_host`, `claw_scheduler_service`, `claw_time_sync_service`,
`claw_mcp_service`): `create` takes injected callbacks and explicit paths and
limits (start from `XXX_DEFAULT_CONFIG()`; components hold no hidden fallback
values), `apply_settings` consumes the component's
typed settings, `get_ref` exposes the borrowed `claw_service_ref`, and
`stop`/`delete` quiesce borrowers and keep the owner alive on failure. `runtime/agent_host` owns device Session streams and reply correlation,
while the Rust framework owns Agent execution. Shared components are grouped by
responsibility under `components/`, keeping their existing component names:

| Directory | Components | Boundary |
| --- | --- | --- |
| `foundation/` | `claw_utils`, `settings`, `claw_hw_registry`, `claw_hw_board` | Shared utilities, admission lifecycle, NVS storage, hardware resource ownership and board-manager bridge |
| `runtime/` | `claw_lua_runtime`, `agent_host`, `app_registry` | Lua execution, device Sessions and Lua App packages |
| `network/` | `wifi_manager`, `captive_dns`, `http_reuse`, `mcp_protocol`, `mcp_mdns` | Connectivity, transport, shared protocols and discovery |
| `media/` | `audio_hub`, `audio_playback`, `display_service`, `esp_painter` | Audio and display resources and rendering |
| `ui/` | `system_ui`, `claw_console` | Launcher, screens, device interaction and the REPL engine |
| `build_support/` | `skill_builder`, `lua_module_builder` | Build-time resource generation, synchronization and packaging |
| `compat/` | `esp_video` | Temporary external dependency overrides |

Keep module-specific business implementations in `lua_modules/`; do not recreate
a generic service directory or a shared application shell. Service assembly,
lifecycle order, module registration and cross-domain bridges live in each
application's `main/` composition root (`application/edge_agent/main/app_runtime.c`,
`app_bridges.c`, `app_lua_modules.c`); components never depend on an application.

`claw-skill` is the sole Skill registry and package service. Lua and CLI call the
same registry through `claw_agent.h`. DATA publication/removal updates the shared
snapshot; SYSTEM stays read-only, and partial mutations must not be replayed.

## Component settings

Components own settings schemas and validation. `app_config` coordinates per-component revisions, single-record persistence, asynchronous application and rollback; `main` injects application callbacks. Shared settings code owns independent NVS handles and never depends on application services. The configuration management task exists only while an operation runs. Replaceable native services are borrowed through stable `claw_service_ref` objects; quiesce their leases before stopping/deleting an owner, and retain the reference until Lua/CLI borrowers are destroyed.
