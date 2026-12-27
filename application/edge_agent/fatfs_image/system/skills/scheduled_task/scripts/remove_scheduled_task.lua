local scheduler = require("scheduler")
local router = require("router")

local TASK_ID_MAX_BYTES = 56
local WAKE_RULE_ID = "im_any_message_agent"
local OUT_MESSAGE_RULE_ID = "agent_out_message"
local MESSAGE_EVENT_TYPE = "message"

local function operation_error(err, operation, task_id)
    err.operation = operation
    err.task_id = task_id
    return err
end

local function run()
    local task_id = type(args) == "table" and args.task_id or nil
    if type(task_id) ~= "string" or #task_id > TASK_ID_MAX_BYTES or not task_id:match("^[a-z0-9_-]+$") then
        return nil, { code = "invalid_argument", field = "task_id",
            message = "Expected 1 to 56 lowercase letters, digits, underscores, or hyphens" }
    end

    local schedule, err = scheduler.get(task_id)
    if not schedule then return nil, operation_error(err, "scheduler.get", task_id) end

    local rule_ids = {}
    if schedule.event_type ~= MESSAGE_EVENT_TYPE then
        local schedules, list_err = scheduler.list()
        if not schedules then return nil, operation_error(list_err, "scheduler.list", task_id) end

        local shared = false
        for _, other in ipairs(schedules) do
            if other.id ~= task_id and other.event_type == schedule.event_type and other.event_key == schedule.event_key then
                shared = true
                break
            end
        end

        if not shared then
            local rules, rule_err = router.list()
            if not rules then return nil, operation_error(rule_err, "router.list", task_id) end
            for _, rule in ipairs(rules) do
                local match = rule.match
                if rule.id ~= WAKE_RULE_ID and rule.id ~= OUT_MESSAGE_RULE_ID and match and
                    match.event_type == schedule.event_type and match.event_key == schedule.event_key then
                    rule_ids[#rule_ids + 1] = rule.id
                end
            end
        end
    end

    local removed, remove_err = scheduler.remove(task_id)
    if not removed then return nil, operation_error(remove_err, "scheduler.remove", task_id) end

    local removed_rule_ids, failed_rule_ids, first_err = {}, {}, nil
    for _, rule_id in ipairs(rule_ids) do
        local rule_removed, rule_err = router.remove(rule_id)
        if rule_removed then
            removed_rule_ids[#removed_rule_ids + 1] = rule_id
        else
            failed_rule_ids[#failed_rule_ids + 1] = rule_id
            first_err = first_err or rule_err
        end
    end
    if first_err then
        return nil, { code = first_err.code, message = first_err.message, operation = "router.remove",
            task_id = task_id, schedule_removed = true, removed_rule_ids = removed_rule_ids,
            failed_rule_ids = failed_rule_ids }
    end
    return { status = "removed", task_id = task_id, removed_rule_ids = removed_rule_ids }
end

return run()
