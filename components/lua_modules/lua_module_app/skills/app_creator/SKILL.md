---
{
  "name": "app_creator",
  "description": "Create, update, or remove a launcher App (a Lua program started from the device UI); not for Skills. For create or update, activate it together with lua_package_authoring and builtin_lua_modules."
}
---

# App Creator

Runtime Apps live in `<APPS_ROOT>/<app_id>/`; SYSTEM Apps are read-only. Use `skill_creator` when the model, not the UI, should invoke the behavior.

## Create Or Update

1. In one batch, get `<APPS_ROOT>` with `lua_exec` `{"path":"{CUR_SKILL_DIR}/scripts/resolve_apps_root.lua","args":{}}` (stop on error) and activate any companion skill not yet loaded.
2. If `<APPS_ROOT>/<app_id>/` exists and the user did not ask to update that id, ask whether to update it or use another id; write nothing until answered.
3. Write the scripts first and `launcher.json` last:

   ```json
   {"schema_version": 1, "id": "app_id", "display_name": "Name", "entry": "scripts/main.lua"}
   ```

   `id` matches the directory and uses 1–63 of `A-Z a-z 0-9 _ -`; `display_name` fits 39 UTF-8 bytes; paths are package-relative. For `icon`, `args`, `order`, `visible`, `run_mode` or `commands`, read `{CUR_SKILL_DIR}/references/app-package-spec.md`. Never fabricate JPEG data; when image generation is configured you may generate icons or assets with `require("image_gen")` and resize them with `require("image")` to fit App size limits (512 KiB/file, 2 MiB/project), otherwise omit `icon`.
4. Run `require("runtime").check({path=...})` on every written script. If `launcher.json` sets `icon`, confirm the file exists with exact case; publication silently drops a missing icon.
5. Publish with `return require("app").publish("app_id")` and report its result as is. It validates the manifest, so do not re-check it by hand.

For a UI, use `lvgl` for widgets, forms, settings, lists and scrolling, and `display` for games, animations, gauges, visualizations and camera overlays; a job owns the screen through one of them. For a widget UI with a custom-drawn area, let `lvgl` own the screen and show a `display.OffscreenCanvas` with `picture:set_pixels(canvas)`.

Do not start a UI App unless the user asks to run/verify it; when started, check failures with `app.status(job_id)` and never cite errors or line numbers not returned by a tool.

## Remove

Only on an explicit request for that exact id: check `app.list()` first—if `manage_mode` is `"readonly"` (a SYSTEM App under `/system`), refuse immediately without calling `storage.remove_tree` or writing probe files. Otherwise run `return require("app").remove("app_id")`; `readonly_app` also means a SYSTEM App.
