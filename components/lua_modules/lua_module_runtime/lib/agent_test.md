# agent_test

`require("agent_test")` runs 1–64 Lua cases with explicit module doubles.
It requires registered `json` and `storage` modules. Use
`runtime.check({code=...})` or `runtime.check({path=...})` first for compilation
without execution. A successful syntax check does not test hardware or dependencies.

```lua
local test = require("agent_test")
return test.run {
    code = "return args.a + args.b",
    schema = {a={type="number",required=true}, b={type="number",required=true}},
    cases = {
        {name="sum", args={a=2,b=3}, expected=5},
        {name="zero", args={a=0,b=0}, expected=0},
    }
}
```

`run({code|path, cases, schema?, modules?})` returns `{passed,failed,elapsed_ms,cases}`.
Each case contains `name?`, `args?`, `expected`, optional `modules` and optional
`verify(actual)` assertion callback instead of equality. The report contains each
case's pass flag, elapsed CPU time and failure message. Assertion failures remain
in the report; syntax/I/O failures return `nil, detail` or raise an ordinary Lua error.
`validate(args,schema)` returns `{valid=true}` or `nil,{code="invalid_args",message}`.
Schema fields support `type`, `required`, `integer`, `min`, and `max`.

Every case receives a fresh environment, copied input and copied module tables.
Its `require` resolves only explicitly supplied doubles; it cannot load firmware
modules. No storage, OS, package loader or runtime API is provided to the subject.
Doubles and verification callbacks are trusted caller code and may themselves
perform operations: this is a test harness, not an isolation/security boundary.
String-library metatables retain Lua's ordinary behavior. Table nesting is bounded
to 32, cycles are rejected, and source is at most 64 KiB. Cases share the calling
job's allocation/deadline/cancellation budget. An infinite case terminates the
job at its deadline, so submit tests with a finite `timeout_ms`; it cannot produce
a completed report for that case. Tests do not imply physical-device validation.
