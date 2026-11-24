local app, ipc = require("app"), require("thread").ipc
if args and args.check_display then
    for _, open in ipairs({require("display").open, require("lvgl").init}) do
        local ok, err = pcall(open)
        assert(not ok and tostring(err):find("background Apps", 1, true), "expected background display denial")
    end
    if args.child then return true end
    local script = require("runtime").context().script_path
    local child = assert(require("thread").start(script, {check_display=true, child=true}, {watch=true}))
    assert(ipc.wait({child.watch}, 3000)[child.watch] == "terminal")
    local result = assert(child.watch:result())
    assert(result.status == "done" and result.value == true)
    return {root_denied=true, child_denied=true}
end
local receipt = assert(app.send_command("ipc_ui_test", "ping", {origin="peer"}, {reply=true}))
local _, denied = app.send_command("ipc_ui_test", "missing", {})
assert(denied.code == "denied")
while true do
    local result = assert(app.command_result(receipt.command_id))
    if result.status == "replied" then assert(result.value == "peer"); return result end
    assert(result.status == "pending")
    ipc.wait({}, 10)
end
