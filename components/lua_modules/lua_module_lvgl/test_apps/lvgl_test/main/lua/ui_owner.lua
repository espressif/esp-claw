-- Owns the UI that ui_feedback.lua drives from a second job; probe stages hand control back and forth.
local lvgl, probe = require("lvgl"), require("probe")
lvgl.init()
local screen = lvgl.create_screen()
lvgl.label(screen, {text="Status", align="top_mid", y=8})
local button = lvgl.button(screen, {align="center", w=100, h=40})
local label = lvgl.label(button, {text="Before", align="center"})
button:on("clicked", function(event)
    assert(event.synthetic)
    label:set_text("Clicked")
end)
button:on("released", function() error("expected callback failure") end)
screen:load()
probe.set(probe.READY)
while probe.get() ~= probe.FINISH do
    lvgl.process_events(20)
    if probe.get() == probe.DELETE then
        button:delete()
        probe.set(probe.DELETED)
    end
end
lvgl.deinit()
return true
