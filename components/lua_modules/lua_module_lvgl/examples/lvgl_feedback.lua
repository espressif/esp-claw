-- Run as a finite lua_exec job on a board with LVGL/display/storage support.
local lvgl, image, storage, runtime = require("lvgl"), require("image"), require("storage"), require("runtime")
lvgl.init()
local screen = lvgl.create_screen()
local label = lvgl.label(screen, {text="Before",align="top_mid",y=8})
local button = lvgl.button(screen, {text="Test",align="center",w=100,h=40})
local clicked = false
button:on("clicked", function(event)
    assert(event.synthetic)
    clicked = true
    label:set_text("Clicked")
end)
screen:load()
local target
for _, node in ipairs(assert(lvgl.inspect()).nodes) do
    if node.type == "button" then target = node.target end
end
assert(target)
assert(lvgl.dispatch_event({target=target,event="clicked"}).status == "accepted")
lvgl.process_events(0)
assert(clicked)
local frame <close> = assert(lvgl.screenshot())
local path = storage.join_path(storage.get_root_dir(), "ui-feedback-" .. runtime.context().job_id .. ".jpg")
local capture = assert(image.save_file(path, frame))
local tree = assert(lvgl.inspect())
lvgl.deinit()
return {capture=capture,tree=tree,clicked=clicked}
