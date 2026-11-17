-- Host fixture supplies an active UI job; calls run from a second job in its session.
local ui, fixture = require("lvgl"), require("fixture")
assert(ui.status().initialized and ui.status().owner_job_id ~= "")
assert(not pcall(require("events").process_events, 0), "inspector must not drain the owner's callbacks")
local tree = assert(ui.inspect())
assert(not tree.truncated and #tree.nodes >= 3)
local target
for _, node in ipairs(tree.nodes) do if node.type == "button" then target = node.target end end
assert(target)
assert(ui.inspect({max_nodes=1}).truncated)
assert(ui.test_event({target=target,event="clicked"}).synthetic)
local clicked = false
for _ = 1, 1000 do
    for _, node in ipairs(assert(ui.inspect()).nodes) do if node.text == "Clicked" then clicked = true end end
    if clicked then break end
    fixture.delay()
end
assert(clicked, "owner callback did not update the label")
assert(ui.test_event({target=target,event="released"}).synthetic)
local callback_logged = false
for _ = 1, 1000 do
    local logs = assert(fixture.diagnostics({job_id=ui.status().owner_job_id})).logs.log
    if logs:find("lvgl.callback",1,true) and logs:find("stack traceback:",1,true) then callback_logged = true; break end
    fixture.delay()
end
assert(callback_logged, "callback traceback was not retained in the owner log")
local capture = assert(ui.screenshot(fixture.data_root .. "/screen.png"))
assert(capture.mime_type == "image/png" and capture.width == 96 and capture.height == 64 and capture.bytes > 100)
assert(type(capture.captured_at_us) == "string")
local again, detail = ui.screenshot(fixture.data_root .. "/screen.png")
assert(again == nil and detail.code == "already_exists")
local small, size_error = ui.screenshot(fixture.data_root .. "/small.png", {max_bytes=100})
assert(small == nil and size_error.code == "too_large")
local denied, denied_error = ui.screenshot("/etc/capture.png")
assert(denied == nil and denied_error.code == "path_denied")
local invalid, event_error = ui.test_event({target=target,event="delete"})
assert(invalid == nil and event_error.code == "invalid_args")
fixture.delete()
local stale, stale_error = ui.test_event({target=target,event="clicked"})
assert(stale == nil and stale_error.code == "not_found")
fixture.finish()
return {passed=true}
