---
{
  "name": "message_rules",
  "description": "Create, list, change, disable or remove persistent rules that act on incoming chat messages or other events without waiting for the agent, such as saving every message that starts with a keyword while normal replies continue. Not for timers.",
  "metadata": {"manage_mode": "readonly"}
}
---

# Message rules

A message rule runs a Lua script for every matching text message, including messages in new sessions, and the agent still replies.

## Create

Run `{CUR_SKILL_DIR}/scripts/add_message_rule.lua` with `lua_exec`. It writes the action script, checks its syntax and inserts the rule before the first rule that hands messages to the agent. Pass this JSON as the top-level `lua_exec` arguments object (`path` and `args` are top-level siblings — do not nest `path` inside `args` or combine `path` with `code`):

```json
{"path":"{CUR_SKILL_DIR}/scripts/add_message_rule.lua","args":{"rule_id":"ledger","keyword":"记账","script":"local storage = require(\"storage\")\nlocal file, err = io.open(storage.join_path(storage.get_root_dir(), \"ledger.txt\"), \"ab\")\nif not file then return nil, {code = \"io_error\", message = err} end\nlocal ok, write_err = file:write(args.text, \"\\n\")\nfile:close()\nif not ok then return nil, {code = \"io_error\", message = write_err} end\nreturn true"}}
```

- `rule_id`: new ID of 1–63 lowercase letters, digits, underscores or hyphens; it also names the script file.
- `script`: Lua source of the action. It receives the message as `args.text`. On an operational failure it returns `nil, {code = ..., message = ...}`; a failing script does not block the agent reply.
- `keyword`: optional; without it the rule runs for every text message. `text_match_rule` is `prefix` (default) or `exact`. `prefix` requires ASCII whitespace or the end of text after the keyword; to match a keyword directly followed by other characters, omit `keyword` and check the prefix inside the script.
- `description` (at most 159 UTF-8 bytes; keep it concise, ~50 Chinese characters) and `script_timeout_ms` (1–30000, default 5000) are optional. When a rule persists incoming messages automatically, set one concise sentence stating that the rule already records them in the requested format so later sessions do not duplicate or reformat the file.

Report the rule as created only when the result has `status = "saved"`, using `rule_id` and `script_path`; otherwise report the returned `code`, `field` and `message`.

## List, change, disable or remove

List rules with `require("router").list()`; `router.get(id)` returns one. To change the trigger or pause a rule, edit the returned definition and save it with `router.update`, which keeps the rule's position:

```lua
local router = require("router")
local rule, err = router.get("ledger")
if not rule then return nil, err end
rule.match.text = "TODO" -- new keyword; set rule.enabled = false to pause, true to resume
return router.update(rule)
```

To change what the rule does, rewrite its script, the path in `actions[1].input.path`; the next matching message runs the new version. To remove a rule, call `router.remove(id)` and delete its script with `os.remove`.
