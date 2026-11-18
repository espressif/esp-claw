---
{
  "name": "lua_package_authoring",
  "description": "Author or update Lua scripts bundled in an explicitly requested runtime Skill or launcher App; use with the owning creator, not for running existing packages or adding native firmware services."
}
---

# Lua Package Authoring

Use this skill when `skill_creator` or `app_creator` needs new or updated bundled Lua scripts. The owning creator controls the package directory, manifest or Skill definition, update scope, removal, and publication. This skill must leave `skill.publish/remove` and `app.publish/remove` to the owning creator.

Lua can only compose modules already compiled into the device. If the requested behavior needs a missing driver, native service, Kconfig option, or firmware component, return that limitation to the owning creator instead of fabricating an API.

## Authoring Flow

1. Use the package kind, id, and absolute target directory resolved by the owning creator.
2. Activate `builtin_lua_modules` and read the documentation for every module the implementation will import.
3. Read a nearby bundled test only when it provides a relevant API or resource-lifecycle example.
4. Write the smallest complete set of scripts. A package may own one or more scripts; do not force unrelated actions into one file.
5. Read the completed files back and verify imports, documented APIs, arguments, package-local paths, cleanup, and expected output.
6. Return control to the owning creator for package verification and publication.

Do not infer undocumented functions from module names or test code from a different module.

## Package Paths

For a runtime Skill:

- Store scripts under `<SKILLS_ROOT>/<skill_id>/scripts/`.
- Reference them from `SKILL.md` with `{CUR_SKILL_DIR}/scripts/<file>.lua`.
- Do not reference files owned by an App or another Skill.
- Document synchronous or asynchronous tool execution as described below.

For a launcher App:

- Store scripts under `<APPS_ROOT>/<app_id>/scripts/`.
- Keep the `launcher.json` entry package-relative, such as `scripts/main.lua`.
- The runtime's controlled `require` searcher checks the running script directory before configured Lua library directories, so modules beside the entry script can be loaded with `require("module_name")`. Registered native modules retain precedence; changing `package.path` does not add arbitrary search roots.
- Derive asset paths from `require("runtime").context().script_path`, then resolve the App directory. For a `scripts/main.lua` entry, `script_path:match("^(.*)/scripts/[^/]+$")` gives the package directory. Do not hard-code `/system`, `/fatfs`, or an SD mount point, or assume the Lua `debug` library is exposed.
- Do not reference files owned by a Skill or another App.

For writable user data, use `storage.get_root_dir()` with `storage.join_path(...)`. Reject unsafe user-controlled path fragments, addresses, GPIOs, sizes, and other resource identifiers before use. Reuse stable filenames during updates instead of creating numbered variants.

## Arguments And Results

- Runtime exposes the package arguments as the global `args` object.
- Use `arg_schema` when typed defaults or validation materially improve correctness.
- Keep output concise and predictable enough for the caller or launcher log to interpret.
- At a critical failure point, print a short contextual error and return or raise the actual error.
- Do not hide partial failure or report success before the operation completes.

## Resource Safety

- Acquire hardware, files, sockets, screens, and other resources as late as practical and release every acquired resource.
- Add protected execution and cleanup only when resources must be released on failure; do not add empty cleanup scaffolding.
- Never busy-wait. Use the documented delay module for timed loops.
- Keep async log volume bounded and make cancellation leave owned hardware in a safe state.

## Runtime Skill Execution

Use `lua_exec` for bounded Skill work whose result is needed in the current turn. Its input contains the absolute bundled `.lua` path, an optional object `args`, and an optional `timeout_ms`; omitting it uses the host default (normally 60000 ms). Set a finite timeout for bounded work.

Use `lua_run` for loops, monitors, animations, games, display holds, or Skill work that must outlive the current tool call. Give long-running jobs a stable `name`. Use `exclusive` for singleton hardware such as display or audio. Use `replace:true` only when the user explicitly wants to replace a conflicting job.

- Omitted `timeout_ms` uses the host default; explicit zero runs until cancelled, within inherited deadlines.
- The default runtime admits four ordinary jobs concurrently, with a separate router slot.
- Active jobs with the same `name` or non-empty `exclusive` group conflict.
- Logs use a bounded host buffer (normally 4096 bytes). Return structured values for results; logs may be evicted.

Document only the execution details that affect each Skill script: path, arguments, execution mode, non-default job policy, success result, and meaningful failure output. Use `lua_jobs` with `action:"get"` for a status snapshot and `lua_jobs` with `action:"tail"` with the previous returned sequence offset for incremental logs.

## Launcher App Execution

The launcher executes an App entry asynchronously with the manifest `args`. The App creator owns the launcher contract; do not add `lua_exec` instructions to the App package. Do not start a long-lived App merely to validate its package.

## Verification And Failure Handling

Do not execute a script merely as a syntax check when it could mutate files, contact a network service, operate hardware, or take over the display. Run it only when validation is safe and within the user's request.

Report script errors accurately. Retry only when the failure is understood, the retry is safe, and the corrected input still matches the user's request. Do not silently change user-provided arguments, replace a running job, or execute another script as a fallback.
