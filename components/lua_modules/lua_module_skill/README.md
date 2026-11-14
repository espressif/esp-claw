# Skill packages

`require("skill").publish(id)` validates a complete existing DATA Skill package and
refreshes its shared Rust registry. `require("skill").remove(id)` removes a runtime package and
refreshes the registry. Firmware-baked SYSTEM packages cannot be removed.

Both functions accept an id matching `[A-Za-z0-9_-]`, 1..63 bytes, and return
`{skill_id=id}` or `nil, {code,message}`. Invalid arguments raise Lua errors.
File operations belong to `storage`; publishing does not create a manifest or download files.
Registry and storage locks are owned by the shared Rust registry, never by a Lua VM.
Calls perform bounded synchronous filesystem work; an update already in progress returns a busy error.
Deletion may be partial if storage fails; do not automatically retry an entire script.

```lua
return require("skill").publish("example_skill")
```
Publishing/removing a Skill refreshes the same catalog used by existing Agents.
Use `skill_reload` after external filesystem changes. Discovery, validation, package
removal and document activation belong to `agent-framework/crates/claw-skill`;
this module contains only typed Lua bindings to `claw_agent.h`.

Source/expanded documents and catalog output are limited to 64 KiB, with at most
64 catalog entries. Oversized results fail without truncation. Failed reloads
retain the previous snapshot. SYSTEM is read-only; DATA wins duplicate ids.
