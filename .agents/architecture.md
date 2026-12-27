# Architecture

Read this before changing service ownership, module boundaries, event flow, or settings. When those change, keep the LikeC4 models in `pages/architecture/` synchronized; model layout, view conventions and maintenance rules live in [`pages/architecture/README.md`](../pages/architecture/README.md).

## Core Data Flow

1. IM channels, scheduler jobs, Lua scripts, startup hooks, or CLI commands publish events or submit requests.
2. `claw_event_router` matches events against the DATA root's `router_rules/router_rules.json` and executes `agent_input`, `im_send`, `run_script`, `emit_event`, or `drop` actions with bounded concurrency across trusted Session keys. Lua scripts compose typed module APIs.
3. The native `agent_host` owns numeric Rust Session streams through `claw_agent.h`. The Rust Agent builds context, calls the LLM, executes four firmware Lua tools plus its internal tools, and persists state; the application bridge converts borrowed service events into router events.
4. Outbound messages call the unified IM Gateway, which selects a private platform backend by `channel + chat_id`.

## Subsystem Map

- **Composition root** (`application/edge_agent/main/`): `main.c` boots the board, config and HTTP entry; `app_runtime.c` resolves storage paths, creates/starts/stops every native service in dependency order (admission via `components/foundation/claw_utils/include/claw_lifecycle.h`) and binds live settings; `app_bridges.c` connects Agent, Router, IM and scheduler callbacks; `app_lua_modules.c` installs every compiled Lua module through `components/runtime/claw_lua_runtime/include/claw_lua_module_registry.h`; `app_cli.c` and `app_ui.c` wire the console and System UI. Other applications (for example `application/mcp_server_point/`) compose only the objects they need.
- **Agent core** (`agent-framework/crates/claw-agent/`, `claw-core/`, `claw-api/`, and `claw-cabi/`): request queue, context building, LLM backend runtime, tool-call loop, media inference, interrupts, context persistence, and response delivery.
- **Event router** (`components/lua_modules/lua_module_router/`): declarative event routing and actions backed by router rules in DATA.
- **Lua runtime** (`components/runtime/claw_lua_runtime/`): bounded jobs, trusted host context, cancellation, structured results and result files.
- **Console** (`components/ui/claw_console/`): REPL engine and the built-in streaming `file read`/`file write` utilities. Each component owns its business commands (`agent_host_console`, `claw_lua_console`, `claw_hw_registry_console`, `claw_scheduler_console`, `claw_event_router_console`); `app_cli.c` composes them.
- **Native services** (`components/lua_modules/*/src/`): IM, scheduler, router, time sync, MCP server and store package manager implementations belong to their Lua module; see [Implementation Ownership](#implementation-ownership).
- **Memory** (`agent-framework/crates/claw-memory/`): append-only transcripts, profile documents, long-term facts, persistence, and context compaction seams.
- **Skills** (`agent-framework/crates/claw-skill/`, component `skills/` directories): one Rust registry owns discovery, document activation and DATA package publication/removal. Agent, CLI and Lua share it through the C ABI; there is no C registry or persistent loaded-skill state.
- **Apps** (`components/runtime/app_registry/`, SYSTEM/DATA `apps/` directories): standalone Lua App packages consumed by the System UI Launcher.
- **Lua modules** (`components/lua_modules/`): Lua drivers and higher-level modules for hardware, media, HTTP server, storage, threading, JSON, board manager, Agent, IM, search and native service calls.
- **Board manager** (`application/edge_agent/boards/`): board metadata, peripheral YAML, board setup code, board defaults, optional local components, and optional board FATFS overlays.
- **FATFS images** (`application/edge_agent/fatfs_image/`): build-time source trees for the SYSTEM and DATA images; see [filesystem.md](filesystem.md).
- **App config** (`application/edge_agent/components/app_config/`): component settings catalogue, revisions and persistence.
- **HTTP config service** (`application/edge_agent/components/http_server/`): local device configuration server and embedded frontend.

## Keep the Agent Loop Small

`agent-framework/crates/claw-core/` is the critical runtime path: it builds iteration context, calls the LLM backend, executes tools, persists context, handles interrupts, and emits responses. Keep changes there narrow and justified; if a behavior can live in a native service, Lua module, skill, router rule, board overlay, or context provider, keep it out of the core loop.

## Extend Through Lua Modules, Skills and Apps

- Each Lua module exports a `claw_lua_module_desc_t`; `app_lua_modules.c` adds descriptors with their service context to the boot-time `claw_lua_module_registry` and installs every compiled module once. Do not reintroduce a generic business RPC registry or per-function model tools. Module layout and registration rules live in [lua-module-spec.md](spec/lua-module-spec.md).
- Persistent connections and state belong to native service instances injected by the application, not to Lua modules.
- Keep generic modules free of board assumptions: guard hardware modules with the existing Kconfig and board capability checks, and put board-specific setup in the board directory or board manager data.
- Skills carry model know-how and workflows; prefer Lua modules over native services for callable firmware functions. Skill package mutations update the shared `claw-skill` snapshot; SYSTEM stays read-only, and partial mutations must not be replayed.
- Standalone Lua Apps are independent of Skills; the System UI Launcher consumes them through the App registry.

## Implementation Ownership

Business-specific native services live in their Lua module's `src/` directory. The application owns their persistent handles; module visibility never owns service lifetime. A replaceable service exposes one owner object beside its core (`claw_im_host`, `claw_scheduler_service`, `claw_time_sync_service`, `claw_mcp_service`):

- `create` takes injected callbacks plus explicit paths and limits, starting from `XXX_DEFAULT_CONFIG()`; components hold no hidden fallback values.
- `apply_settings` consumes the component's typed settings.
- `get_ref` exposes the borrowed `claw_service_ref`. `stop`/`delete` quiesce borrower leases first and keep the owner alive on failure; the reference outlives every Lua/CLI borrower.

`runtime/agent_host` owns device Session streams and reply correlation, while the Rust framework owns Agent execution.

Service assembly, lifecycle order, module registration and cross-domain bridges live in each application's `main/` composition root (`app_runtime.c`, `app_bridges.c`, `app_lua_modules.c`). Components never depend on an application; do not recreate a generic service directory or a shared application shell. Shared components are grouped by responsibility under `components/`, keeping their existing component names:

| Directory | Components | Boundary |
| --- | --- | --- |
| `foundation/` | `claw_utils`, `settings`, `claw_hw_registry`, `claw_hw_board` | Shared utilities, admission lifecycle, NVS storage, hardware resource ownership and board-manager bridge |
| `runtime/` | `claw_lua_runtime`, `agent_host`, `app_registry` | Lua execution, device Sessions and Lua App packages |
| `network/` | `wifi_manager`, `captive_dns`, `http_reuse`, `mcp_protocol`, `mcp_mdns` | Connectivity, transport, shared protocols and discovery |
| `media/` | `audio_hub`, `audio_playback`, `display_service`, `esp_painter`, `canvas2d` | Audio and display resources and rendering |
| `ui/` | `system_ui`, `claw_console` | Launcher, screens, device interaction and the REPL engine |
| `build_support/` | `skill_builder`, `lua_module_builder` | Build-time resource generation, synchronization and packaging |
| `compat/` | `esp_video`, `fatfs_time` | Temporary external dependency overrides |

## Component Settings

Components own settings schemas and validation. `app_config` coordinates per-component revisions, single-record persistence, asynchronous application and rollback; `main` injects application callbacks. Shared settings code owns independent NVS handles and never depends on application services. The configuration management task exists only while an operation runs.

- Component-owned `*_settings.def` files drive C capacities/defaults/validation and the generated frontend types (`pnpm build` regenerates them; `pnpm typecheck` fails when they are stale). Register schema ownership in `application/edge_agent/components/app_config/app_config_catalog.c`.
- Each component persists one versioned record in NVS `app`; per-field keys left by old firmware are ignored and must not be erased automatically.
- HTTP writes return an operation ID: acceptance is not application success, so report saved/active revisions and failures separately.
