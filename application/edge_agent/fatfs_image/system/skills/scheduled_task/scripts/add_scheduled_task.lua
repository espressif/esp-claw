local scheduler = require("scheduler")
local router = require("router")

local WAKE_RULE_ID = "im_any_message_agent"
local TASK_ID_MAX_BYTES = 56
local SCRIPT_TIMEOUT_MAX_MS = 30000
local DELAY_S_MAX = 366 * 24 * 60 * 60
local EPOCH_MAX_MS = "253402300799999"
local RUN_COUNT_MAX = 2147483647
local SCHEDULE_TEXT_MAX_BYTES = 255
local CRON_MAX_BYTES = 63
local SCHEDULER_CHANNEL_MAX_BYTES = 15
local CHAT_ID_MAX_BYTES = 95
local SCRIPT_PATH_MAX_BYTES = 255

local VALID_MODES = { wake_agent = true, send_message = true, run_script = true }
local VALID_KINDS = { once = true, cron = true, interval = true }

local function invalid(field, message)
    error({ code = "invalid_argument", field = field, message = message }, 0)
end

local function string_arg(key, max_bytes, required)
    local value = args[key]
    if value == nil and not required then return "" end
    if type(value) ~= "string" or (required and value == "") then
        invalid(key, required and "Expected a non-empty string" or "Expected a string")
    end
    if #value > max_bytes or value:find("\0", 1, true) then
        invalid(key, "Expected at most " .. max_bytes .. " bytes without NUL")
    end
    return value
end

local function integer_arg(key, default, maximum)
    local value = args[key]
    if value == nil then return default end
    if type(value) ~= "number" or value < 0 or value > maximum or value % 1 ~= 0 then
        invalid(key, "Expected an integer from 0 to " .. maximum)
    end
    return value
end

local function decimal_less(a, b)
    return #a < #b or (#a == #b and a < b)
end

local function milliseconds(key)
    local value = args[key]
    if type(value) == "number" and value > 0 and value % 1 == 0 then
        value = string.format("%.0f", value)
    end
    if type(value) ~= "string" or not value:match("^%d+$") then
        invalid(key, "Expected positive integer milliseconds")
    end
    value = value:gsub("^0+", "")
    if value == "" or decimal_less(EPOCH_MAX_MS, value) then
        invalid(key, "Expected milliseconds from 1 to " .. EPOCH_MAX_MS)
    end
    return value
end

local function script_args()
    local value = args.script_args
    if value == nil then return {} end
    if type(value) ~= "table" then
        invalid("script_args", "Expected a JSON object")
    end
    local ok, encoded = pcall(require("json").encode, value)
    if not ok or encoded:sub(1, 1) ~= "{" then
        invalid("script_args", "Expected a serializable JSON object")
    end
    return value
end

local function build_rule(task_id, mode, text)
    local rule = {
        enabled = true,
        consume_on_match = false,
        match = { event_type = "schedule", event_key = task_id },
    }
    if mode == "send_message" then
        rule.id = task_id .. "_notify"
        rule.description = "Send a fixed IM message for scheduled task " .. task_id .. "."
        rule.actions = {{ type = "im_send", input = {
            channel = string_arg("chat_channel", SCHEDULER_CHANNEL_MAX_BYTES, true),
            chat_id = string_arg("chat_id", CHAT_ID_MAX_BYTES, true),
            message = text,
        } }}
    else
        local path = string_arg("script_path", SCRIPT_PATH_MAX_BYTES, true)
        if path:sub(1, 1) ~= "/" or path:find("..", 1, true) or not path:match("%.lua$") then
            invalid("script_path", "Expected an absolute .lua path without ..")
        end
        local timeout = integer_arg("script_timeout_ms", 0, SCRIPT_TIMEOUT_MAX_MS)
        rule.id = task_id .. "_run"
        rule.description = "Run a Lua script for scheduled task " .. task_id .. "."
        rule.actions = {{ type = "run_script", input = {
            path = path, args = script_args(), timeout_ms = timeout > 0 and timeout or nil,
        } }}
    end
    return rule
end

local function build_definitions()
    if type(args) ~= "table" then
        invalid("args", "Expected an object")
    end
    local task_id, kind, mode = args.task_id, args.kind, args.mode
    if type(task_id) ~= "string" or #task_id > TASK_ID_MAX_BYTES or not task_id:match("^[a-z0-9_-]+$") then
        invalid("task_id", "Expected 1 to 56 lowercase letters, digits, underscores, or hyphens")
    end
    if not VALID_KINDS[kind] then invalid("kind", "Expected once, cron, or interval") end
    if not VALID_MODES[mode] then invalid("mode", "Expected wake_agent, send_message, or run_script") end

    local enabled = args.enabled
    if enabled ~= nil and type(enabled) ~= "boolean" then
        invalid("enabled", "Expected a boolean")
    end
    local count = integer_arg("trigger_count", 0, RUN_COUNT_MAX)
    local text = string_arg("text", SCHEDULE_TEXT_MAX_BYTES, mode ~= "run_script")
    local schedule = {
        id = task_id, enabled = enabled ~= false, kind = kind, max_runs = count,
        start_at_ms = "0", end_at_ms = "0", interval_ms = "0", cron_expr = "",
        event_type = "schedule", event_key = task_id, source_channel = "time", chat_id = "",
        content_type = "trigger", session_policy = "trigger",
        text = text == "" and task_id or text, payload_json = "{}",
    }
    if kind == "once" then
        if count > 1 then invalid("trigger_count", "A once schedule can run only once") end
        if args.start_at_ms ~= nil and args.delay_s ~= nil then
            invalid("delay_s", "Expected either start_at_ms or delay_s")
        end
        if args.start_at_ms == nil and args.delay_s == nil then
            invalid("start_at_ms", "Expected start_at_ms or delay_s")
        end
        if args.delay_s ~= nil then
            local delay_s = args.delay_s
            if type(delay_s) ~= "number" or delay_s < 1 or delay_s > DELAY_S_MAX or delay_s % 1 ~= 0 then
                invalid("delay_s", "Expected an integer from 1 to " .. DELAY_S_MAX)
            end
            if not require("time").clock().valid then
                error({ code = "clock_unavailable", field = "delay_s", message = "Device wall clock is not set" }, 0)
            end
            -- JSON numbers may decode as floats; keep milliseconds as text on 32-bit Lua.
            schedule.start_at_ms = tostring(os.time() + math.tointeger(delay_s)) .. "000"
        else
            schedule.start_at_ms = milliseconds("start_at_ms")
        end
        schedule.max_runs = 1
        if args.start_at_ms ~= nil and require("time").clock().valid and
            not decimal_less(tostring(os.time()) .. "000", schedule.start_at_ms) then
            invalid("start_at_ms", "The start time must be in the future")
        end
    elseif kind == "cron" then
        if args.delay_s ~= nil then invalid("delay_s", "Only once schedules accept delay_s") end
        schedule.cron_expr = string_arg("cron_expr", CRON_MAX_BYTES, true)
    else
        if args.delay_s ~= nil then invalid("delay_s", "Only once schedules accept delay_s") end
        schedule.interval_ms = milliseconds("interval_ms")
    end

    if mode == "wake_agent" then
        schedule.event_type = "message"
        schedule.event_key = "text"
        schedule.source_channel = string_arg("chat_channel", SCHEDULER_CHANNEL_MAX_BYTES, true)
        schedule.chat_id = string_arg("chat_id", CHAT_ID_MAX_BYTES, true)
        schedule.content_type = "text"
        schedule.session_policy = "chat"
        return schedule
    end
    return schedule, build_rule(task_id, mode, text)
end

local function operation_error(err, operation, task_id, rule_id)
    err.operation = operation
    err.task_id = task_id
    err.router_rule_id = rule_id
    return err
end

local function check_wake_rule()
    local rule, err = router.get(WAKE_RULE_ID)
    if not rule then return nil, err end
    if rule.enabled ~= false then
        for _, action in ipairs(rule.actions) do
            if action.type == "agent_input" then return rule end
        end
    end
    return nil, { code = "invalid_wake_rule", message = "The default message rule must be enabled and have an agent_input action" }
end

local function run()
    local parsed, schedule, rule = pcall(build_definitions)
    if not parsed then
        if type(schedule) == "table" then return nil, schedule end
        error(schedule, 0)
    end
    local mode = args.mode
    local task_id = schedule.id
    local rule_id = rule and rule.id or WAKE_RULE_ID

    if mode == "run_script" then
        local valid, err = require("runtime").check({ path = rule.actions[1].input.path })
        if not valid then
            err.field = "script_path"
            return nil, operation_error(err, "runtime.check", task_id, rule_id)
        end
    elseif mode == "wake_agent" then
        local wake_rule, err = check_wake_rule()
        if not wake_rule then return nil, operation_error(err, "router.get", task_id, rule_id) end
    end

    local existing, read_err = scheduler.get(task_id)
    if existing then
        return nil, operation_error({ code = "conflict", field = "task_id", message = "A schedule with this ID already exists" },
            "scheduler.get", task_id, rule_id)
    end
    if read_err.code ~= "not_found" then
        return nil, operation_error(read_err, "scheduler.get", task_id, rule_id)
    end
    if rule then
        local added, err = router.add(rule)
        if not added then return nil, operation_error(err, "router.add", task_id, rule_id) end
    end
    local added, err = scheduler.add(schedule)
    if not added then
        if rule then
            local removed, cleanup_err = router.remove(rule_id)
            err.rule_cleanup = removed and "removed" or "failed"
            err.cleanup_error = cleanup_err
        end
        return nil, operation_error(err, "scheduler.add", task_id, rule_id)
    end

    return {
        status = "saved", task_id = task_id, mode = mode, kind = schedule.kind, schedule = added,
        router_rule_id = rule_id, trigger_count = schedule.max_runs, enabled = schedule.enabled,
        start_at_ms = schedule.start_at_ms, interval_ms = schedule.interval_ms, cron_expr = schedule.cron_expr,
    }
end

return run()
