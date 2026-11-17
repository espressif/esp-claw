local runtime = require("runtime")
assert(runtime.check({code="error('compile only')"}).valid)
local valid, err = runtime.check({code="return )"})
assert(valid == nil and err.code == "syntax_error" and err.line == 1)
local report = assert(require("agent_test").run {
    code="return args.value * require('sensor').scale",
    modules={sensor={scale=2}},
    schema={value={type="number",required=true}},
    cases={{args={value=3},expected=6},{args={value=0},expected=0}},
})
assert(report.passed == 2 and report.failed == 0)
local resources, detail = runtime.resources()
assert(resources or detail.code == "not_supported")
local diagnostics = assert(runtime.diagnostics())
assert(diagnostics.job.job_id == runtime.context().job_id)
return {tests=report,capabilities=runtime.capabilities(),resources=resources}
