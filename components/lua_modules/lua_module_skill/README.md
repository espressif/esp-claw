# Skill packages

`require("skill").publish(id)` validates a complete existing DATA Skill package and
refreshes its native registry. `require("skill").remove(id)` removes a runtime package and
refreshes the registry. Firmware-baked SYSTEM packages cannot be removed.

Both functions accept an id matching `[A-Za-z0-9_-]`, 1..63 bytes, and return
`{skill_id=id}` or `nil, {code,message}`. Invalid arguments raise Lua errors.
File operations belong to `storage`; publishing does not create a manifest or download files.
Registry and storage locks are owned by the native registry, never by a Lua VM.
Calls block until the registry operation finishes; a busy registry can return a timeout.
Deletion may be partial if storage fails; do not automatically retry an entire script.

```lua
return require("skill").publish("example_skill")
```
After publishing/removing a Skill, use the framework `skill_reload` tool to refresh
the Rust Agent catalog. Skill activation stays with the Agent framework.
