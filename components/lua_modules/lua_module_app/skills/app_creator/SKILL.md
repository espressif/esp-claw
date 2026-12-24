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
3. Plan what must survive a restart (see **App Data**). Write the scripts first and `launcher.json` last:

   ```json
   {"schema_version": 1, "id": "app_id", "display_name": "Name", "entry": "scripts/main.lua"}
   ```

   `id` matches the directory and uses 1–63 of `A-Z a-z 0-9 _ -`; `display_name` fits 39 UTF-8 bytes; paths are package-relative. For `icon`, `args`, `order`, `visible`, `run_mode` or `commands`, read `{CUR_SKILL_DIR}/references/app-package-spec.md`. Never fabricate JPEG data; when image generation is configured you may generate icons or assets with `require("image_gen")` and resize them with `require("image")` to fit App size limits (512 KiB/file, 2 MiB/project), otherwise omit `icon`.
4. Run `require("runtime").check({path=...})` on every written script. If `launcher.json` sets `icon`, confirm the file exists with exact case; publication silently drops a missing icon.
5. Publish with `return require("app").publish("app_id")` and report its result as is. It validates the manifest, so do not re-check it by hand.

For a UI, use `lvgl` for widgets, forms, settings, lists and scrolling, and `display` for games, animations, gauges, visualizations and camera overlays; a job owns the screen through one of them. For a widget UI with a custom-drawn area, let `lvgl` own the screen and show a `display.OffscreenCanvas` with `picture:set_pixels(canvas)`.

Do not start a UI App unless the user asks to run/verify it; when started, check failures with `app.status(job_id)` and never cite errors or line numbers not returned by a tool.

## App Data

| Data | Where it belongs |
| --- | --- |
| Bundled assets | Read from the package. Never write user data there. |
| UI objects, transient readings, hardware handles | RAM only. Stateless Apps need no data directory. |
| Preferences, best scores, progress | Save only what matters next time. Treat `args` as temporary overrides. For small tables, see `app_data` in `builtin_lua_modules`. |
| User originals and unfinished work | Keep photos, drawings and drafts as files. Save drafts separately from originals. Respect existing media folders and user-selected locations. |
| Thumbnails, indexes and other caches | Keep separate, limit their size and make them safe to delete and rebuild. |

For App-owned files use `app_data.dir()` or `storage.join_path(storage.get_root_dir(), "app_data", app.id())`. Create directories on demand. Store relative paths or stable IDs, not mount points.

- **Save:** Use one writer per file. Save important changes promptly, batch frequent edits and keep I/O out of rendering. System cancellation can skip exit callbacks.
- **Recover:** Distinguish missing data from a failed read. Never overwrite unreadable files with defaults. Check writes and close results; replace originals only after a successful temporary write. Report failures and keep unsaved work.
- **Update or remove:** Preserve unknown fields and verify migrated data before retiring the old copy. Clearing caches, resetting preferences or removing the package must not delete user work.

## Remove

Only on an explicit request for that exact id: check `app.list()` first—if `manage_mode` is `"readonly"` (a SYSTEM App under `/system`), refuse immediately without calling `storage.remove_tree` or writing probe files. Otherwise run `return require("app").remove("app_id")`; `readonly_app` also means a SYSTEM App.
