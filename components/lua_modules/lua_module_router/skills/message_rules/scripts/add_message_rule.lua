local router = require("router")
local runtime = require("runtime")
local storage = require("storage")

-- Router rule IDs hold at most 63 bytes; the ID also names the action script.
local RULE_ID_MAX_BYTES = 63
local SCRIPT_DIR = "scripts/message_rules"
local MESSAGE_EVENT_TYPE = "message"
local MATCH_RULES = { prefix = true, exact = true }

local function invalid(field, message)
    return nil, { code = "invalid_argument", field = field, message = message }
end

local function operation_error(err, operation)
    err = type(err) == "table" and err or { code = "io_error", message = tostring(err) }
    err.operation = operation
    return nil, err
end

local function agent_rule_id(rules)
    for _, rule in ipairs(rules) do
        if rule.match and rule.match.event_type == MESSAGE_EVENT_TYPE then
            for _, action in ipairs(rule.actions) do
                if action.type == "agent_input" then return rule.id end
            end
        end
    end
end

local function write_script(path, source)
    local file, err = io.open(path, "wb")
    if not file then return nil, err end
    local written, write_err = file:write(source)
    local closed, close_err = file:close()
    if not written then return nil, write_err end
    if not closed then return nil, close_err end
    return true
end

local function run()
    if type(args) ~= "table" then return invalid("args", "Expected an object") end
    local rule_id, source, keyword = args.rule_id, args.script, args.keyword
    if type(rule_id) ~= "string" or #rule_id > RULE_ID_MAX_BYTES or not rule_id:match("^[a-z0-9_-]+$") then
        return invalid("rule_id", "Expected 1 to 63 lowercase letters, digits, underscores, or hyphens")
    end
    if type(source) ~= "string" or source == "" then return invalid("script", "Expected the action script source") end
    if keyword ~= nil and (type(keyword) ~= "string" or keyword == "") then
        return invalid("keyword", "Expected a non-empty string")
    end
    local match_rule = args.text_match_rule or "prefix"
    if not MATCH_RULES[match_rule] then return invalid("text_match_rule", "Expected prefix or exact") end

    local rules, list_err = router.list()
    if not rules then return operation_error(list_err, "router.list") end
    for _, rule in ipairs(rules) do
        if rule.id == rule_id then
            return nil, { code = "conflict", field = "rule_id", message = "A rule with this ID already exists" }
        end
    end
    local before = agent_rule_id(rules)
    if not before then return nil, { code = "not_found", message = "No message rule hands messages to the agent" } end

    local dir = storage.join_path(storage.get_root_dir(), SCRIPT_DIR)
    local made, mkdir_err = storage.mkdir(dir)
    if not made then return operation_error(mkdir_err, "storage.mkdir") end
    local path = storage.join_path(dir, rule_id .. ".lua")
    -- Cleanup below removes the file, so never take over one this call did not create.
    if storage.exists(path) then
        return nil, { code = "conflict", field = "rule_id", message = "A script for this rule ID already exists at " .. path }
    end
    local written, write_err = write_script(path, source)
    if not written then
        os.remove(path)
        return operation_error(write_err, "io.write")
    end
    local checked, check_err = runtime.check({ path = path })
    if not checked then
        os.remove(path)
        check_err.field = "script"
        return operation_error(check_err, "runtime.check")
    end

    local saved, save_err = router.insert_before({
        id = rule_id, description = args.description, consume_on_match = false,
        match = { event_type = MESSAGE_EVENT_TYPE, content_type = "text", text = keyword,
            text_match_rule = keyword and match_rule or nil },
        actions = {{ type = "run_script", fail_open = true, input = {
            path = path, args = { text = "{{event.text}}" }, timeout_ms = args.script_timeout_ms,
        } }},
    }, before)
    if not saved then
        os.remove(path)
        return operation_error(save_err, "router.insert_before")
    end
    return { status = saved.status, rule_id = rule_id, script_path = path, before_rule_id = before }
end

return run()
