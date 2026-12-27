---
{
  "name": "lua_package_authoring",
  "description": "Write or update the Lua scripts of a runtime Skill or launcher App; use with skill_creator or app_creator."
}
---

# Lua Package Authoring

The owning creator decides the package id, directory, and publication. Lua can only use modules compiled into this firmware; when a needed module, driver, or Kconfig option is missing, report it instead of inventing an API.

## Flow

1. Read docs only for the modules the scripts will import, in one `lua_exec` as `builtin_lua_modules` shows. Add a module test only when it shows a needed API or cleanup pattern. Use only documented functions.
2. Write the smallest complete set of scripts under `<package>/scripts/`.
3. After writing, run `require("runtime").check({path=...})` on each script and compare imports, arguments, paths, and cleanup with the docs.

## Rules

- Paths: an App entry is package-relative, such as `scripts/main.lua`; get the package directory with `require("runtime").context().script_path:match("^(.*)/scripts/[^/]+$")`. A Skill references its scripts as `{CUR_SKILL_DIR}/scripts/<file>.lua`. Modules beside a script load with `require("name")`. Never hard-code `/system`, `/fatfs`, or a mount point, and never use another package's files.
- Writable data goes under `storage.join_path(storage.get_root_dir(), ...)`. Validate user-supplied paths, GPIOs, and sizes.
- Arguments arrive in the global `args`. Return structured results, keep logs short, and surface the real error on failure.
- Acquire resources late and release all of them, never busy-wait (use the delay module), and leave hardware safe on cancel.
- Do not run a script to test it when it writes files, uses the network or hardware, or takes the display.

## Skill Script Execution

In `SKILL.md`, tell the model how to run each script: `lua_exec` with `path`, `args`, and a finite `timeout_ms` for short work whose result is needed now; `lua_run` with a stable `name` for loops, UIs, and long jobs, plus `exclusive` (such as `"display"`) for singleton hardware. Use `replace:true` only when the user asks to replace a running job.
