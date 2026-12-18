# AGENTS.md

ESP-Claw is an ESP-IDF firmware project for running an AI agent framework on Espressif IoT devices. This file holds the rules every task needs; read a linked guide only when the task touches its topic.

## Repository Map

| Path | Contents |
| --- | --- |
| `application/edge_agent/` | Main firmware: `main/` composition root, `boards/`, `fatfs_image/`, app-local components (`app_config`, `http_server` and its settings UI) |
| `application/mcp_server_point/` | Standalone MCP server application |
| `agent-framework/` | Rust Agent runtime, exposed to firmware through `claw_agent.h` |
| `components/` | Reusable firmware components grouped by responsibility; Lua modules and their native services live in `components/lua_modules/` |
| `docs/` | End-user docs site (zh-cn and en) |
| `pages/architecture/` | LikeC4 architecture models |
| `tools/` | Host-side developer tools |

## Rules for Every Task

- Use modular design with clear responsibilities, ownership, and boundaries; avoid circular dependencies, and components never depend on an application.
- Every runtime state belongs to an object instance; prefer explicit ownership and data flow over hidden global state, and protect shared mutable state with documented ownership or synchronization.
- Check return values, handle allocation failures, and clean up partially initialized resources.
- Avoid magic numbers and strings; use named constants, enums, macros, Kconfig options, or shared config keys.
- Keep source files under 1500 lines where practical and functions focused.
- READMEs describe the current state only; do not record work-in-progress notes, change history, or debugging steps in them.
- Add only tests with lasting, general value; do not add one-off tests that merely pin a single change.
- Before committing, remove temporary code, debug output, stray files, and stale documentation.
- Never hard-code `/fatfs`; writable paths go through `CLAW_PATH_DATA`.
- Keep `agent-framework/crates/claw-core/` changes narrow; prefer a native service, Lua module, skill or router rule.
- Firmware changes must at least build the affected board configuration.

## Read When

| Task | Guide |
| --- | --- |
| Building, flashing, versioning or tagging releases, or running any test | [build-and-test.md](.agents/build-and-test.md) |
| Changing services, ownership, module boundaries, event flow, or settings | [architecture.md](.agents/architecture.md) |
| Adding image files, choosing runtime paths, or referencing files from skills, Apps or Lua | [filesystem.md](.agents/filesystem.md) |
| Writing C | [c.md](.agents/coding_styles/c.md) |
| Writing Rust | [rust.md](.agents/coding_styles/rust.md) |
| Adding or changing a Lua module or driver | [lua-module-spec.md](.agents/spec/lua-module-spec.md) |
| Writing a skill | [skill-package-spec.md](components/build_support/skill_builder/skills/skill_creator/references/skill-package-spec.md), [COMPONENT_SKILL_BUILD.md](components/build_support/skill_builder/COMPONENT_SKILL_BUILD.md) |
| Writing a Lua App | [app-package-spec.md](components/lua_modules/lua_module_app/skills/app_creator/references/app-package-spec.md) |
| Changing user-visible behavior or docs | [docs.md](.agents/docs.md) |

## Maintaining This File

Keep only rules that apply to every task plus the routing table; put topic details in `.agents/` and add a row here. Update the guides when a workflow changes; stale agent docs are worse than missing prose.
