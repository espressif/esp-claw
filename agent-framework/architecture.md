# Implementation ownership

`claw-agent` is the assembled AgentSystem API. `claw-core` owns the runtime worker,
Sessions, context construction and the LLM/tool loop. `claw-api` implements model
backends; `claw-tool` owns typed Rust tools. Firmware exposes four Lua execution
and job-control tools alongside Rust internal tools.

`claw-memory`, `claw-context` and `claw-persistence` own durable memory and context.
`claw-skill` owns discovery, immutable catalog snapshots, document activation and
DATA package publication/removal. Agent projections, CLI and Lua share one registry.

`claw-interface` supplies filesystem, HTTP, thread, clock and executor contracts;
`claw-sys` implements ESP-IDF backends. `claw-cabi` exposes numeric Sessions and
the shared Skill service to C, and calls the injected Lua runtime for model tools.
`claw-cli` is a host application and is not linked into firmware.

Firmware service implementations belong to their Lua module under
`components/lua_modules/`: IM, router, scheduler, MCP server and system time sync.
The application owns persistent service handles; binding registration only selects
Lua visibility. `components/runtime/agent_host` owns device Session streams,
caller identity and reply routing; it does not implement another Agent loop.
`components/runtime/claw_lua_runtime` and `claw_utils` are shared host facilities.

There is no capability registry, C Skill registry, or `components/claw_modules`
component layer. Storage paths are supplied by the application; DATA takes
priority over the read-only SYSTEM image.
