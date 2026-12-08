---
{
  "name": "message_rules",
  "description": "Create, list or remove persistent rules that act on incoming chat messages or other events without waiting for the agent, such as saving every message that starts with a keyword while normal replies continue. Not for timers.",
  "metadata": {"manage_mode": "readonly"}
}
---

# Message rules

A rule runs for every matching event, including messages in new sessions. Run each step with `lua_exec`.

1. Write the action script under `storage.get_root_dir()` with `io.open`, then check it with `require("runtime").check({path = path})`. The script receives the original message as `args.text`. On an operational failure it returns `nil, {code = ..., message = ...}`.
2. Insert the rule before the first message rule with an `agent_input` action, and keep `consume_on_match = false` so the agent still replies:

```lua
local router = require("router")
local storage = require("storage")
local path = storage.join_path(storage.get_root_dir(), "scripts/chat_shortcut.lua")
local checked, check_err = require("runtime").check({path = path})
if not checked then return nil, check_err end
local agent_rule
for _, rule in ipairs(router.list()) do
    for _, action in ipairs(rule.actions) do
        if not agent_rule and rule.match and rule.match.event_type == "message" and action.type == "agent_input" then
            agent_rule = rule.id
        end
    end
end
if not agent_rule then return nil, {code = "not_found", message = "No message rule hands messages to the agent"} end
return router.insert_before({
    id = "chat_shortcut", consume_on_match = false,
    match = {event_type = "message", content_type = "text", text = "记账", text_match_rule = "prefix"},
    actions = {{type = "run_script", fail_open = true, input = {path = path, args = {text = "{{event.text}}"}}}},
}, agent_rule)
```

The `prefix` matcher requires ASCII whitespace or the end of text after the keyword. To match a keyword directly followed by other characters, omit `text` and `text_match_rule` and check the prefix inside the script. `fail_open` on the action lets the agent rule still handle the message when the script fails.

Report the rule as created only when `insert_before` returns `status = "saved"`; otherwise report the returned `code`, `field` and `message`. List rules with `router.list()`. To remove one, call `router.remove(id)` and delete its script.
