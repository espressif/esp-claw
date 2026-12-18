-- Deterministic tests with explicit module doubles; never load firmware modules in the subject.
local runtime = require("runtime")
local json = require("json")
local M = {}
local MAX_CASES, MAX_DEPTH, MAX_SOURCE = 64, 32, 65536

local function copy(value, seen, depth)
    if type(value) ~= "table" or value == json.null then return value end
    depth = (depth or 0) + 1
    assert(depth <= MAX_DEPTH, "test input nesting exceeds limit")
    seen = seen or {}
    assert(not seen[value], "cyclic test input")
    seen[value] = true
    local result = {}
    for k, v in pairs(value) do result[k] = copy(v, seen, depth) end
    seen[value] = nil
    return result
end

local function equal(a, b, depth)
    if type(a) ~= type(b) then return false end
    if type(a) ~= "table" or a == json.null or b == json.null then return a == b end
    depth = (depth or 0) + 1
    if depth > MAX_DEPTH then return false end
    for k, v in pairs(a) do if not equal(v, b[k], depth) then return false end end
    for k in pairs(b) do if a[k] == nil then return false end end
    return true
end

local function validate(args, schema)
    assert(type(args) == "table", "args must be a table")
    for name, spec in pairs(schema or {}) do
        assert(type(name) == "string" and type(spec) == "table", "invalid parameter schema")
        local value = args[name]
        if value == nil then
            assert(not spec.required, "missing parameter: " .. name)
        else
            assert(not spec.type or type(value) == spec.type, "parameter type: " .. name)
            assert(not spec.integer or (type(value) == "number" and math.type(value) == "integer"), "parameter integer: " .. name)
            assert(not spec.min or (type(value) == "number" and value >= spec.min), "parameter minimum: " .. name)
            assert(not spec.max or (type(value) == "number" and value <= spec.max), "parameter maximum: " .. name)
        end
    end
end

function M.validate(args, schema)
    local ok, message = pcall(validate, args, schema)
    if not ok then return nil, {code = "invalid_args", message = tostring(message)} end
    return {valid = true}
end

function M.run(options)
    assert(type(options) == "table", "test options required")
    local checked, err = runtime.check({code = options.code, path = options.path})
    if not checked then return nil, err end
    local source = options.code
    if not source then
        local file <close> = assert(io.open(options.path, "rb"))
        source = file:read(MAX_SOURCE) or ""
    end
    assert(type(options.cases) == "table" and #options.cases > 0 and #options.cases <= MAX_CASES, "supply 1..64 cases")
    local count = 0
    for index, case in pairs(options.cases) do
        assert(type(index) == "number" and math.type(index) == "integer" and index >= 1 and index <= #options.cases,
            "cases must be a dense array")
        assert(type(case) == "table", "each case must be a table")
        count = count + 1
    end
    assert(count == #options.cases, "cases must be a dense array")
    local report = {passed = 0, failed = 0, cases = json.array({})}
    local started = os.clock()
    for i, case in ipairs(options.cases) do
        local begin = os.clock()
        local result = {name = case.name or tostring(i)}
        local ok, failure = pcall(function()
            local input = copy(case.args or {})
            validate(input, options.schema)
            local modules = copy(case.modules or options.modules or {})
            local env = {
                args = input, assert = assert, error = error, ipairs = ipairs, pairs = pairs,
                next = next, select = select, tonumber = tonumber, tostring = tostring, type = type,
                pcall = pcall, xpcall = xpcall, rawequal = rawequal, rawget = rawget, rawset = rawset,
                math = copy(math), string = copy(string), table = copy(table), utf8 = copy(utf8),
                require = function(name)
                    assert(modules[name] ~= nil, "test module requires an explicit double: " .. tostring(name))
                    return modules[name]
                end,
            }
            env._G = env
            local subject = assert(load(source, options.path and ("@" .. options.path) or "=agent_test", "t", env))
            local actual, detail = subject()
            assert(not (actual == nil and detail ~= nil), type(detail) == "table" and detail.message or tostring(detail))
            if case.verify then
                assert(type(case.verify) == "function", "verify must be a function")
                case.verify(actual)
            else
                assert(equal(actual, case.expected), "returned value differs from expected")
            end
        end)
        result.passed = ok
        result.elapsed_ms = math.floor((os.clock() - begin) * 1000)
        if ok then report.passed = report.passed + 1
        else result.error = tostring(failure); report.failed = report.failed + 1 end
        report.cases[#report.cases + 1] = result
    end
    report.elapsed_ms = math.floor((os.clock() - started) * 1000)
    return report
end

return M
