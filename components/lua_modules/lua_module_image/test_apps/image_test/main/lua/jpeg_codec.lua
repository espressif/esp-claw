-- Pass {codec=true} where the JPEG codec is available; otherwise conversions must fail cleanly.
local image, probe = require("image"), require("frame_probe")
local W, H = 32, 16
local source <close> = probe.pattern(W, H, "RGBP")
if not (args and args.codec) then
    assert(not pcall(image.convert, source, image.JPEG), "JPEG encode needs a codec")
    return true
end
local jpeg <close> = image.convert(source, image.JPEG)
local info = jpeg:info()
assert(info.pixel_format == "JPEG" and info.width == W and info.height == H and info.bytes > 0)
assert(jpeg:data():sub(1, 2) == "\xff\xd8", "missing JPEG start-of-image marker")
local decoded <close> = image.convert(jpeg, image.RGB565)
info = decoded:info()
assert(info.pixel_format == "RGBP" and info.width == W and info.height == H and info.bytes == W * H * 2)
return true
