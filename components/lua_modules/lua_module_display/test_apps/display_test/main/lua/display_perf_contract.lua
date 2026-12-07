local display = require("display")
local time = require("time")
local options = type(args) == "table" and args or {}
local frames = math.tointeger(options.frames or 120)
assert(frames and frames > 0 and frames <= 500)

for pass = 1, 2 do
    local buffers, framebuffer_bytes, elapsed_ms, present_us
    do
        local screen <close> = assert(display.open())
        local ctx = screen:getContext("2d")
        local info = screen:info()
        buffers, framebuffer_bytes = info.buffers, info.framebufferBytes
        screen:beginFrame({ clear = "#101820" })
        screen:endFrame()
        local start_ms = time.millis()
        present_us = 0
        for i = 1, frames do
            screen:beginFrame()
            ctx.fillStyle = i % 2 == 0 and "#2050a0" or "#70b030"
            ctx:fillRect(12, 12, 64, 64)
            assert(screen:endFrame())
            local stats = screen:stats()
            assert(stats.dirtyPixels == 4096)
            present_us = present_us + stats.presentUs
        end
        elapsed_ms = time.millis() - start_ms
    end
    print(string.format("[display_perf_contract] pass=%d buffers=%d frames=%d fb_bytes=%d total_ms=%d avg_present_us=%d",
        pass, buffers, frames, framebuffer_bytes, elapsed_ms, present_us // frames))
end
