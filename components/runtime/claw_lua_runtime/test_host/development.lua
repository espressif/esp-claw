local runtime = require("runtime")
local test = require("agent_test")
local storage = require("storage")

assert(runtime.check({code = "error('must never execute')"}).valid)
local valid, err = runtime.check({code = "local a =\nreturn"})
assert(valid == nil and err.code == "syntax_error" and err.line == 2)
valid, err = runtime.check({path = "/etc/passwd"})
assert(valid == nil and err.code == "path_denied")
assert(not pcall(runtime.check, {code = "return 1", path = "/system/x"}))
assert(runtime.check({path = runtime.context().script_path}).valid)

local report = test.run {
    code = "return args.a + require('sensor').read()",
    schema = {a = {type = "number", required = true, integer = true, min = 0}},
    modules = {sensor = {read = function() return 3 end}},
    cases = {
        {name = "sum", args = {a = 2}, expected = 5},
        {name = "zero", args = {a = 0}, expected = 3},
        {name = "invalid", args = {a = -1}, expected = 2},
        {name = "mismatch", args = {a = 1}, expected = 0},
    },
}
assert(report.passed == 2 and report.failed == 2)
assert(report.cases[3].error:find("parameter minimum", 1, true))
report = test.run {code = "return require('storage').write_file('/bad','x')", cases = {{expected = true}}}
assert(report.failed == 1 and report.cases[1].error:find("explicit double", 1, true))
report = test.run {code = "args.value.x=2; return args.value", cases = {
    {args = {value = {x = 1}}, expected = {x = 2}},
    {args = {value = {x = 0}}, verify = function(value) assert(value.x == 2) end},
}}
assert(report.passed == 2)
assert(test.validate({n = 2}, {n = {type = "number", integer = true}}).valid)
valid, err = test.validate({}, {n = {required = true}})
assert(valid == nil and err.code == "invalid_args")

local capability = runtime.capabilities()
assert(#capability.modules > 0)
assert(capability.modules[1].readiness == "unknown")
local resources, detail = runtime.resources()
assert(resources or detail.code == "not_supported")
if resources then
    local screen = assert(runtime.resources("device:test-screen"))[1]
    assert(screen.policy == "exclusive" and screen.users == 1 and not screen.available)
    assert(screen.owner == "lua/job/1111111111111111" and screen.job_id == "1111111111111111")
    local bus = assert(runtime.resources("device:test-bus"))[1]
    assert(bus.policy == "shared" and bus.available)
    local unknown, unknown_error = runtime.resources("device:missing")
    assert(unknown == nil and unknown_error.code == "not_found")
end

local path = storage.join_path(storage.get_root_dir(), "diagnostic-marker.txt")
storage.write_file(path, "marker")
local diagnostic = runtime.diagnostics({max_bytes = 256})
assert(diagnostic.job.job_id == runtime.context().job_id)
assert(diagnostic.logs.log:find("storage.write_file", 1, true))
local missing, missing_error = runtime.diagnostics({job_id = "0000000000000000"})
assert(missing == nil and missing_error.code == "not_found")
assert(not pcall(runtime.diagnostics, {since_seq = "18446744073709551616"}))
assert(not pcall(test.run, {code="return true",cases={unexpected={expected=true}}}))
return {passed = true}
