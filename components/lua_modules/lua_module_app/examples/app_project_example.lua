-- Documentation fixture: returns a complete package template without installing it.
return {
    app_id = "hello_app",
    files = {
        ["launcher.json"] = [[{"schema_version":1,"id":"hello_app","display_name":"Hello App","entry":"scripts/main.lua","args":{"message":"Hello ESP-Claw"},"visible":true}]],
        ["scripts/main.lua"] = [=[
local display = require("display")
local helper = require("helper")
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
screen:beginFrame({clear="#102030"})
ctx.font = "24px sans-serif"
ctx.fillStyle = "#ffffff"
ctx.textBaseline = "top"
ctx:fillText(helper.message(args), 24, 40)
screen:endFrame()
print("hello_app ready")
while true do screen:poll(1000) end
]=],
        ["scripts/helper.lua"] = [[return {message=function(args) return args.message or "Hello" end}]],
    },
}
