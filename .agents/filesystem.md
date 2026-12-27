# Filesystem Layout

Read this before adding files to the firmware images, choosing a runtime path, or referencing files from skills, Apps or Lua modules.

## Runtime Roots

The firmware configures these logical filesystem roots at boot through `claw_paths`:

- `CLAW_PATH_SYSTEM` is mounted at `/system`. It is read-only and contains firmware-baked skills, App packages, built-in Lua modules, Lua docs/tests, board image overlays, and `.recovery` seed files.
- `CLAW_PATH_DATA` is the writable storage root. It is `/fatfs` when flash storage is used, or the board-manager SD card mount point when an SD card is available.
- `CLAW_PATH_TEMP` is the small RAM filesystem at `/ramfs`, set only on PSRAM boards, cleared on reboot and writable from Lua. Scripts get names there from `os.tmpname`; persistent data and write-then-rename replacements belong in DATA.
- Never hard-code `/fatfs` for writable paths in reusable code or docs. Use `claw_paths_join(CLAW_PATH_DATA, ...)` in C and `storage.get_root_dir()` plus `storage.join_path(...)` in Lua.

## What Lives Where

- Firmware-baked skills live under `/system/skills/` and runtime-installed skills under the DATA root's `skills/`; the registry scans both, and DATA wins on id conflicts. Inside `SKILL.md`, reference bundled scripts as `{CUR_SKILL_DIR}/scripts/...`, never as fixed paths.
- Firmware-baked Apps live under `/system/apps/` and runtime Apps under the DATA root's `apps/`; Apps and Skills must not own or reference each other's files.
- Router rules, scheduler rules, memory, sessions, inbox, and user-generated files live under DATA. Recovery defaults are stored under `/system/.recovery` and copied into DATA only when missing.
- Built-in Lua libraries are staged under `/system/scripts/builtin/lib`; their docs, the generated Lua module docs and examples are bundled into the `builtin_lua_modules` skill and should be accessed via that skill's `{CUR_SKILL_DIR}` paths.

## Build-Time Images

Shared build-time FATFS defaults live in `application/edge_agent/fatfs_image/`, one subdirectory per partition. The SYSTEM tree (`fatfs_image/system/`) is staged into `build/system_fs_image/`, the selected board's `boards/<vendor>/<board>/fatfs_image/` overlay is copied on top, then component skills, built-in Lua scripts/docs and Lua module `fs_image/` trees are synced in.

- Board and Lua module overlays target SYSTEM only, never DATA, and hidden entries are skipped.
- Edit source FATFS content or board overlays, never the staged output.
