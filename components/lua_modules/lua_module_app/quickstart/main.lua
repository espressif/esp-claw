local display = require("display")
local image = require("image")
local storage = require("storage")
local runtime = require("runtime")

local package_dir = assert(runtime.context().script_path:match("^(.*)/scripts/main%.lua$"))
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
local info = screen:info()
do
    local frame <close> = image.load_file(storage.join_path(package_dir, "assets/photo.jpg"))
    local photo = frame:info()
    -- Fit the whole photo inside the screen, centered.
    local scale = math.min(info.width / photo.width, info.height / photo.height)
    local w, h = photo.width * scale, photo.height * scale
    screen:beginFrame({clear = "#101820"})
    ctx:drawImage(frame, (info.width - w) / 2, (info.height - h) / 2, w, h)
    screen:endFrame()
end

if args.capture_path then
    local frame <close> = assert(screen:screenshot())
    local capture, err = image.save_file(args.capture_path, frame)
    assert(capture, err and err.message)
    print("PHOTO_APP_CAPTURE", capture.path)
end
print("PHOTO_APP_READY", info.width, info.height)
while true do screen:poll(1000) end
