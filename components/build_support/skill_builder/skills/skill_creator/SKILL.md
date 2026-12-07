---
{
  "name": "skill_creator",
  "description": "Create, update, or remove an on-device runtime Skill when the user explicitly asks to manage a Skill; not for generic feature requests, Apps, or firmware changes."
}
---

# Skill Creator

Prefer an existing Skill that already covers the request, and use `app_creator` for launcher Apps. When the request needs firmware work, such as a native service, driver, Kconfig option, or SYSTEM Skill, say so and use `plan_enter` to plan it with the user.

## Create Or Update

1. In one batch, get `<SKILLS_ROOT>` with `lua_exec` `{"path":"{CUR_SKILL_DIR}/scripts/resolve_skills_root.lua","args":{}}` (stop on error) and read `{CUR_SKILL_DIR}/references/skill-package-spec.md`. For Lua scripts, also activate `lua_package_authoring` and `builtin_lua_modules`.
2. If `<SKILLS_ROOT>/<skill_id>/` exists and the user did not ask to update that id, ask before writing anything. When updating, keep unrelated content.
3. Use the smallest shape that works: instructions only, adding references or scripts only when needed, and no placeholders.
4. Write supporting files first and `SKILL.md` last:

   ```md
   ---
   {"name": "skill_id", "description": "The user request this Skill handles."}
   ---

   # Title
   ```

5. Check the frontmatter JSON, id, paths, and documented script arguments, and run `require("runtime").check({path=...})` on each script.
6. Publish with `return require("skill").publish("skill_id")` and report its result as is.

## Remove

Only on an explicit request for that exact id: `return require("skill").remove("skill_id")`. `readonly_skill` means a SYSTEM Skill.
