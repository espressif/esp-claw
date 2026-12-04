-- Checks crop/rotate against a Lua reference.
local image, probe = require("image"), require("frame_probe")

local W, H = 7, 5

local function reference(data, bpp, x, y, cw, ch, angle)
    local ow, oh = cw, ch
    if angle == 90 or angle == 270 then
        ow, oh = ch, cw
    end
    local out = {}
    for oy = 0, oh - 1 do
        for ox = 0, ow - 1 do
            local sx, sy
            if angle == 0 then
                sx, sy = ox, oy
            elseif angle == 90 then
                sx, sy = oy, ch - 1 - ox
            elseif angle == 180 then
                sx, sy = cw - 1 - ox, ch - 1 - oy
            else
                sx, sy = cw - 1 - oy, ox
            end
            local i = ((y + sy) * W + x + sx) * bpp
            out[#out + 1] = data:sub(i + 1, i + bpp)
        end
    end
    return table.concat(out), ow, oh
end

local function expect(frame, data, w, h, fourcc, label)
    local info = frame:info()
    assert(info.valid and info.width == w and info.height == h and info.pixel_format == fourcc,
        string.format("%s: got %dx%d %s", label, info.width, info.height, tostring(info.pixel_format)))
    assert(info.bytes == #data and frame:data() == data, label .. ": pixel mismatch")
end

local function expect_error(pattern, fn, ...)
    local ok, err = pcall(fn, ...)
    assert(not ok and tostring(err):find(pattern, 1, true), string.format("expected '%s', got %s", pattern, tostring(err)))
end

for _, case in ipairs({{"GREY", 1}, {"RGBP", 2}}) do
    local fourcc, bpp = case[1], case[2]
    local source <close> = probe.pattern(W, H, fourcc)
    local data = source:data()

    for _, rect in ipairs({{0, 0, W, H}, {1, 2, 4, 3}, {6, 4, 1, 1}, {0, 4, W, 1}, {3, 0, 2, H}}) do
        local x, y, cw, ch = rect[1], rect[2], rect[3], rect[4]
        local label = string.format("%s crop %d,%d %dx%d", fourcc, x, y, cw, ch)
        local cropped <close> = image.crop(source, {x = x, y = y, width = cw, height = ch})
        local want, ow, oh = reference(data, bpp, x, y, cw, ch, 0)
        expect(cropped, want, ow, oh, fourcc, label)
        for _, angle in ipairs({90, 180, 270}) do
            local rotated <close> = image.rotate(cropped, angle)
            want, ow, oh = reference(data, bpp, x, y, cw, ch, angle)
            expect(rotated, want, ow, oh, fourcc, label .. " rotate " .. angle)
        end
    end

    -- Angles are clockwise and normalised modulo 360.
    for _, pair in ipairs({{-90, 270}, {450, 90}, {360, 0}, {-180, 180}}) do
        local rotated <close> = image.rotate(source, pair[1], {format = bpp == 1 and image.GRAY8 or image.RGB565})
        local want, ow, oh = reference(data, bpp, 0, 0, W, H, pair[2])
        expect(rotated, want, ow, oh, fourcc, fourcc .. " rotate " .. pair[1])
    end

    -- Results own their pixels and outlive the source.
    local kept = image.rotate(source, 90)
    local want = reference(data, bpp, 0, 0, W, H, 90)
    local released = probe.pattern(W, H, fourcc)
    local kept_crop = image.crop(released, {x = 2, y = 1, width = 3, height = 2})
    released:release()
    expect(kept, want, H, W, fourcc, fourcc .. " rotate kept")
    expect(kept_crop, reference(data, bpp, 2, 1, 3, 2, 0), 3, 2, fourcc, fourcc .. " crop kept")
    kept:release()
    kept_crop:release()
    expect_error("source frame is released", image.crop, released, {width = 1, height = 1})
    expect_error("source frame is released", image.rotate, released, 90)

    expect_error("outside the 7x5 frame", image.crop, source, {x = 4, y = 0, width = 4, height = 1})
    expect_error("outside the 7x5 frame", image.crop, source, {x = 0, y = 5, width = 1, height = 1})
    expect_error("outside the 7x5 frame", image.crop, source, {x = -1, width = 1, height = 1})
    expect_error("width/height must be positive", image.crop, source, {x = 0, y = 0, width = 0, height = 1})
    expect_error("width/height must be positive", image.crop, source, {height = 1})
    expect_error("opts.x must be an integer", image.crop, source, {x = 1.5, width = 1, height = 1})
    expect_error("opts.width must be an integer", image.crop, source, {width = 2 ^ 40, height = 1})
    expect_error("multiple of 90", image.rotate, source, 45)
    expect_error("must be RGB565 or GRAY8", image.crop, source, {width = 1, height = 1, format = image.JPEG})
    expect_error("must be RGB565 or GRAY8", image.rotate, source, 90, {format = image.YUYV})
    expect_error("invalid format constant", image.rotate, source, 90, {format = 99})
    -- Another output format converts the source before rotating it.
    local other, other_fourcc, other_bpp = image.GRAY8, "GREY", 1
    if bpp == 1 then
        other, other_fourcc, other_bpp = image.RGB565, "RGBP", 2
    end
    local converted <close> = image.rotate(source, 90, {format = other})
    local info = converted:info()
    assert(info.width == H and info.height == W and info.pixel_format == other_fourcc and info.bytes == W * H * other_bpp,
        fourcc .. " rotate as " .. other_fourcc)
    assert(source:data() == data, fourcc .. ": source changed")
end

return true
