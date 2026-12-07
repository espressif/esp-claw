local display, image, storage, runtime = require("display"), require("image"), require("storage"), require("runtime")
local screen <close> = assert(display.open())
local ctx = screen:getContext("2d")
screen:beginFrame({ clear = "#103060" })
ctx.fillStyle = "#f04020"
ctx:fillRect(10, 10, 60, 40)
screen:endFrame()
local frame <close> = assert(screen:screenshot())
return assert(image.save_file(storage.join_path(storage.get_root_dir(), "display-" .. runtime.context().job_id .. ".jpg"), frame))
