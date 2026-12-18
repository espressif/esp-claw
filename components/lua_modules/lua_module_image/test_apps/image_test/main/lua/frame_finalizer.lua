-- Finalizers that release the source frame in the middle of an image call must not free its pixels.
local image, probe = require("image"), require("frame_probe")

local ROUNDS = 30
local MAX_CALLS = 1000
local W, H = 320, 240
local calls = {
    function(source) return image.resize(source, {width = 2 * W, height = 2 * H}) end,
    function(source) return image.convert(source, image.GRAY8) end,
    function(source) return image.rotate(source, 90) end,
}

-- Each round repeats one call on the same source until the source's finalizer runs, either inside
-- a call (a hit, which must still return a valid frame) or between calls (the next call fails).
local hits = 0
for round = 1, ROUNDS do
    local call = calls[round % #calls + 1]
    local source = probe.pattern(W, H, "RGBP")
    local released = false
    setmetatable({}, {__gc = function()
        source:release()
        released = true
    end})
    for _ = 1, MAX_CALLS do
        local ok, frame = pcall(call, source)
        local during = released
        if not ok then
            assert(during and tostring(frame):find("released"), frame)
            break
        end
        assert(frame:info().width > 0)
        frame:release()
        if during then
            hits = hits + 1
            break
        end
    end
    assert(released, "source finalizer never ran")
end
assert(hits > 0, "no finalizer released a source frame inside an image call")
return {hits = hits}
