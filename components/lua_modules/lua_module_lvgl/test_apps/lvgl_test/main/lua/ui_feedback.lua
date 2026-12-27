-- Runs beside ui_owner.lua in the same session and observes or drives the owner's UI only through inspection and job logs.
local ui, image, probe = require("lvgl"), require("image"), require("probe")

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

local clicked = ui.dispatch_event({target=target,event="clicked"})
assert(clicked.status == "accepted" and clicked.synthetic)
wait_for(function()
    for _, node in ipairs(assert(ui.inspect()).nodes) do if node.text == "Clicked" then return true end end
end, "owner callback did not update the label")
assert(ui.dispatch_event({target=target,event="released"}).synthetic)
wait_for(function()
    local logs = probe.logs(status.owner_job_id)
    return logs:find("lvgl.callback", 1, true) and logs:find("stack traceback:", 1, true)
end, "callback traceback was not retained in the owner log")

local frame <close> = assert(ui.screenshot())
local info = frame:info()
assert(info.width == status.width and info.height == status.height and info.pixel_format == "BGR3")
assert(info.bytes == status.width * status.height * 3 and math.type(info.timestamp_us) == "integer")
local png = assert(image.save_file(probe.data_root .. "/screen.png", frame))
assert(png.mime_type == "image/png" and png.width == status.width and png.bytes > 100)
local jpeg_path = probe.data_root .. "/screen.JPG"
local jpeg = assert(image.save_file(jpeg_path, frame))
assert(jpeg.mime_type == "image/jpeg" and jpeg.height == status.height and jpeg.bytes > 100)
local jpeg_file = assert(io.open(jpeg_path, "rb"))
local jpeg_data = jpeg_file:read("a")
jpeg_file:close()
assert(#jpeg_data == jpeg.bytes and jpeg_data:sub(1, 2) == "\255\216" and jpeg_data:sub(-2) == "\255\217")
local invalid, event_error = ui.dispatch_event({target=target,event="delete"})
assert(invalid == nil and event_error.code == "invalid_args")

probe.set(probe.DELETE)
wait_for(function() return probe.get() == probe.DELETED end, "owner did not delete the button")
local stale, stale_error = ui.dispatch_event({target=target,event="clicked"})
assert(stale == nil and stale_error.code == "not_found")
probe.set(probe.FINISH)
return {passed=true}
