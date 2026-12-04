-- Runs beside ui_owner.lua in the same session and observes or drives the owner's UI only through inspection and job logs.
local ui, probe = require("lvgl"), require("probe")

local function wait_for(predicate, message)
    for _ = 1, 1000 do
        if predicate() then return end
        probe.delay()
    end
    error(message)
end

local status = ui.status()
assert(status.initialized and status.owner_job_id ~= "")
assert(not pcall(ui.process_events, 0), "inspector must not drain the owner's callbacks")
local tree = assert(ui.inspect())
assert(not tree.truncated and #tree.nodes >= 3)
local target
for _, node in ipairs(tree.nodes) do if node.type == "button" then target = node.target end end
assert(target)
assert(ui.inspect({max_nodes=1}).truncated)

local clicked = ui.test_event({target=target,event="clicked"})
assert(clicked.status == "accepted" and clicked.synthetic)
wait_for(function()
    for _, node in ipairs(assert(ui.inspect()).nodes) do if node.text == "Clicked" then return true end end
end, "owner callback did not update the label")
assert(ui.test_event({target=target,event="released"}).synthetic)
wait_for(function()
    local logs = probe.logs(status.owner_job_id)
    return logs:find("lvgl.callback", 1, true) and logs:find("stack traceback:", 1, true)
end, "callback traceback was not retained in the owner log")

local path = probe.data_root .. "/screen.png"
os.remove(path)
local capture = assert(ui.screenshot(path))
assert(capture.mime_type == "image/png" and capture.width == status.width and capture.height == status.height and capture.bytes > 100)
assert(type(capture.captured_at_us) == "string")
local again, detail = ui.screenshot(path)
assert(again == nil and detail.code == "already_exists")
local small, size_error = ui.screenshot(probe.data_root .. "/small.png", {max_bytes=100})
assert(small == nil and size_error.code == "too_large")
local denied, denied_error = ui.screenshot("/etc/capture.png")
assert(denied == nil and denied_error.code == "path_denied")
local invalid, event_error = ui.test_event({target=target,event="delete"})
assert(invalid == nil and event_error.code == "invalid_args")

probe.set(probe.DELETE)
wait_for(function() return probe.get() == probe.DELETED end, "owner did not delete the button")
local stale, stale_error = ui.test_event({target=target,event="clicked"})
assert(stale == nil and stale_error.code == "not_found")
probe.set(probe.FINISH)
return {passed=true}
