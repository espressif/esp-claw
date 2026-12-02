---
{
  "name": "llm_inspect_image",
  "description": "Inspect a local image through the llm_inspect Lua module."
}
---

# Image Inspection

Use this skill when the user asks the device to inspect an image already in local storage.
Confirm the path with `storage.stat` or `storage.listdir` and call the module through `lua_exec`:

```lua
return require("llm_inspect").inspect_image({path="<absolute image path>", prompt="Describe the scene and any readable text."})
```

Do not pass remote URLs or invent paths. Keep the prompt focused and report uncertainty
when the image is unclear. For more options, read the `llm_inspect` documentation as
`builtin_lua_modules` shows.
