-- Documentation fixture: returns a complete package template without installing it.
return {
    app_id = "hello_app",
    files = {
        ["launcher.json"] = [[{"schema_version":1,"id":"hello_app","display_name":"Hello App","entry":"scripts/main.lua","args":{"message":"Hello ESP-Claw"},"visible":true}]],
        ["scripts/main.lua"] = [=[
local display, delay = require("display"), require("delay")
local helper = require("helper")
local screen <close> = display.open()
screen:begin({clear="#102030"})
screen:text(24, 40, helper.message(args), {font_size=24, color=0xFFFFFFFF})
screen:present()
print("hello_app ready")
while true do delay.delay_ms(100) end
]=],
        ["scripts/helper.lua"] = [[return {message=function(args) return args.message or "Hello" end}]],
    },
}
