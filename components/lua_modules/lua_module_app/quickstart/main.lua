local display = require("display")
local image = require("image")
local storage = require("storage")
local runtime = require("runtime")
local delay = require("delay")

local package_dir = assert(runtime.context().script_path:match("^(.*)/scripts/main%.lua$"))
local screen <close> = display.open()
local info = screen:info()
do
    local frame <close> = image.load_file(storage.join_path(package_dir, "assets/photo.jpg"))
    screen:begin({clear = "#101820"})
    screen:image(0, 0, frame, {mode = "contain", width = info.width, height = info.height})
    screen:present()
end

if args.capture_path then
    local capture, err = screen:screenshot(args.capture_path)
    assert(capture, err and err.message)
    print("PHOTO_APP_CAPTURE", capture.path)
end
print("PHOTO_APP_READY", info.width, info.height)
while true do delay.delay_ms(100) end
