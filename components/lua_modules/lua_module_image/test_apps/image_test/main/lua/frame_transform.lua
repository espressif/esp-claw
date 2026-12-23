-- Checks crop/rotate/flip/resize/transform against a Lua reference.
local image, probe = require("image"), require("frame_probe")

local W, H = 7, 5

local function reference(data, src_w, bpp, x, y, cw, ch, angle, flip_x, flip_y)
    local ow, oh = cw, ch
    if angle == 90 or angle == 270 then
        ow, oh = ch, cw
    end
    local out = {}
    for oy = 0, oh - 1 do
        local ry = flip_y and (oh - 1 - oy) or oy
        for ox = 0, ow - 1 do
            local rx = flip_x and (ow - 1 - ox) or ox
            local sx, sy
            if angle == 0 then
                sx, sy = rx, ry
            elseif angle == 90 then
                sx, sy = ry, ch - 1 - rx
            elseif angle == 180 then
                sx, sy = cw - 1 - rx, ch - 1 - ry
            else
                sx, sy = cw - 1 - ry, rx
            end
            local i = ((y + sy) * src_w + x + sx) * bpp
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

    -- Check the sampling grid independently of the transform implementation.
    for _, size in ipairs({{W * 20, H * 3}, {11, 8}, {4, 3}}) do
        local w, h = size[1], size[2]
        local expected = {}
        for y = 0, h - 1 do
            for x = 0, w - 1 do
                local i = ((y * H // h) * W + x * W // w) * bpp
                expected[#expected + 1] = data:sub(i + 1, i + bpp)
            end
        end
        local pixels = table.concat(expected)
        local scaled <close> = image.resize(source, {width = w, height = h, filter = "nearest"})
        expect(scaled, pixels, w, h, fourcc, fourcc .. " nearest")
        local reversed <close> = image.transform(source, {width = h, height = w, filter = "nearest", rotate = 90, flip_y = true})
        local want, ow, oh = reference(pixels, w, bpp, 0, 0, w, h, 90, false, true)
        expect(reversed, want, ow, oh, fourcc, fourcc .. " nearest reversed")
    end

    for _, rect in ipairs({{0, 0, W, H}, {1, 2, 4, 3}, {6, 4, 1, 1}, {0, 4, W, 1}, {3, 0, 2, H}}) do
        local x, y, cw, ch = rect[1], rect[2], rect[3], rect[4]
        local label = string.format("%s crop %d,%d %dx%d", fourcc, x, y, cw, ch)
        local cropped <close> = image.crop(source, {x = x, y = y, width = cw, height = ch})
        local want, ow, oh = reference(data, W, bpp, x, y, cw, ch, 0, false, false)
        expect(cropped, want, ow, oh, fourcc, label)
        for _, angle in ipairs({90, 180, 270}) do
            local rotated <close> = image.rotate(cropped, angle)
            want, ow, oh = reference(data, W, bpp, x, y, cw, ch, angle, false, false)
            expect(rotated, want, ow, oh, fourcc, label .. " rotate " .. angle)
        end
    end

    -- Angles are clockwise and normalised modulo 360.
    for _, pair in ipairs({{-90, 270}, {450, 90}, {360, 0}, {-180, 180}}) do
        local rotated <close> = image.rotate(source, pair[1])
        local want, ow, oh = reference(data, W, bpp, 0, 0, W, H, pair[2], false, false)
        expect(rotated, want, ow, oh, fourcc, fourcc .. " rotate " .. pair[1])
    end

    -- Flips in horizontal, vertical and both modes.
    for _, fcase in ipairs({
        {"horizontal", true, false},
        {"vertical", false, true},
        {"both", true, true},
    }) do
        local flipped <close> = image.flip(source, fcase[1])
        local want, ow, oh = reference(data, W, bpp, 0, 0, W, H, 0, fcase[2], fcase[3])
        expect(flipped, want, ow, oh, fourcc, fourcc .. " flip " .. fcase[1])
    end

    -- All rotate + mirror combinations via image.transform (unscaled, 7x5 CPU and 16x8 PPA/CPU).
    for _, angle in ipairs({0, 90, 180, 270}) do
        for _, fx in ipairs({false, true}) do
            for _, fy in ipairs({false, true}) do
                local out <close> = image.transform(source, {
                    crop = {x = 1, y = 1, width = 5, height = 3},
                    rotate = angle,
                    flip_x = fx,
                    flip_y = fy,
                })
                local want, ow, oh = reference(data, W, bpp, 1, 1, 5, 3, angle, fx, fy)
                expect(out, want, ow, oh, fourcc,
                    string.format("%s transform r=%d fx=%s fy=%s", fourcc, angle, tostring(fx), tostring(fy)))
            end
        end
    end

    -- Aligned 32x16 source for PPA-eligible and fallback fused crop+scale+rotate+flip checks.
    local big <close> = probe.pattern(32, 16, fourcc)
    local big_data = big:data()
    for _, angle in ipairs({0, 90, 180, 270}) do
        for _, fx in ipairs({false, true}) do
            for _, fy in ipairs({false, true}) do
                local out <close> = image.transform(big, {
                    crop = {x = 4, y = 2, width = 16, height = 8},
                    rotate = angle,
                    flip_x = fx,
                    flip_y = fy,
                })
                local want, ow, oh = reference(big_data, 32, bpp, 4, 2, 16, 8, angle, fx, fy)
                expect(out, want, ow, oh, fourcc,
                    string.format("%s 32x16 transform r=%d fx=%s fy=%s", fourcc, angle, tostring(fx), tostring(fy)))
            end
        end
    end

    -- A fused transform must match an explicit crop followed by resize.
    local crop_rect = {x = 4, y = 2, width = 16, height = 8}
    local two_step_crop <close> = image.crop(big, crop_rect)
    for _, spec in ipairs({
        {8, 4, "nearest"},
        {10, 6, "nearest"},
        {8, 4, "bilinear"},
        {24, 12, "bilinear"},
        {10, 10, "bilinear"},
    }) do
        local dw, dh, filt = spec[1], spec[2], spec[3]
        local fused <close> = image.transform(big, {crop = crop_rect, width = dw, height = dh, filter = filt})
        local ref <close> = image.resize(two_step_crop, {width = dw, height = dh, filter = filt})
        expect(fused, ref:data(), dw, dh, fourcc,
            string.format("%s fused resize %dx%d %s", fourcc, dw, dh, filt))
    end

    -- Fused crop + scale + rotate + flip matches staged pipeline on exact 1/16 ratios and nearest.
    for _, spec in ipairs({
        {90, true, false, 4, 8, "nearest"},
        {270, false, true, 4, 8, "bilinear"},
        {180, true, true, 24, 12, "bilinear"},
        {90, true, true, 5, 11, "bilinear"},
    }) do
        local angle, fx, fy, dw, dh, filt = spec[1], spec[2], spec[3], spec[4], spec[5], spec[6]
        local fused <close> = image.transform(big, {
            crop = crop_rect,
            rotate = angle,
            flip_x = fx,
            flip_y = fy,
            width = dw,
            height = dh,
            filter = filt,
        })
        local step_w = (angle == 90 or angle == 270) and dh or dw
        local step_h = (angle == 90 or angle == 270) and dw or dh
        local scaled <close> = image.resize(two_step_crop, {width = step_w, height = step_h, filter = filt})
        local rotated <close> = image.rotate(scaled, angle)
        local final_ref = rotated
        local flipped_ref
        if fx and fy then
            flipped_ref = image.flip(rotated, "both")
            final_ref = flipped_ref
        elseif fx then
            flipped_ref = image.flip(rotated, "horizontal")
            final_ref = flipped_ref
        elseif fy then
            flipped_ref = image.flip(rotated, "vertical")
            final_ref = flipped_ref
        end
        local f_info = fused:info()
        assert(f_info.width == dw and f_info.height == dh and f_info.pixel_format == fourcc)
        if angle == 0 or filt == "nearest" or (dw == 5 and dh == 11) then
            -- On non-PPA or nearest filter, CPU runs the exact same inverse math.
            assert(fused:data() == final_ref:data(),
                string.format("%s fused transform mismatch r=%d %dx%d %s", fourcc, angle, dw, dh, filt))
        end
        if flipped_ref then
            flipped_ref:release()
        end
    end

    -- Results own their pixels and outlive the source.
    local kept = image.rotate(source, 90)
    local want = reference(data, W, bpp, 0, 0, W, H, 90, false, false)
    local released = probe.pattern(W, H, fourcc)
    local kept_crop = image.crop(released, {x = 2, y = 1, width = 3, height = 2})
    local kept_flip = image.flip(released, "horizontal")
    released:release()
    expect(kept, want, H, W, fourcc, fourcc .. " rotate kept")
    expect(kept_crop, reference(data, W, bpp, 2, 1, 3, 2, 0, false, false), 3, 2, fourcc, fourcc .. " crop kept")
    expect(kept_flip, reference(data, W, bpp, 0, 0, W, H, 0, true, false), W, H, fourcc, fourcc .. " flip kept")
    kept:release()
    kept_crop:release()
    kept_flip:release()
    expect_error("source frame is released", image.crop, released, {width = 1, height = 1})
    expect_error("source frame is released", image.rotate, released, 90)
    expect_error("source frame is released", image.flip, released, "horizontal")
    expect_error("source frame is released", image.transform, released, {})
    expect_error("source frame is released", image.resize, released, {width = 2, height = 2})

    expect_error("outside the 7x5 frame", image.crop, source, {x = 4, y = 0, width = 4, height = 1})
    expect_error("outside the 7x5 frame", image.crop, source, {x = 0, y = 5, width = 1, height = 1})
    expect_error("outside the 7x5 frame", image.crop, source, {x = -1, width = 1, height = 1})
    expect_error("outside the 7x5 frame", image.transform, source, {crop = {x = 5, width = 3, height = 2}, width = 2, height = 2})
    expect_error("width/height must be positive", image.resize, source, {width = 2})
    expect_error("unsupported filter", image.resize, source, {width = 2, height = 2, filter = "bicubic"})
    expect_error("width/height must be positive", image.crop, source, {x = 0, y = 0, width = 0, height = 1})
    expect_error("width/height must be positive", image.crop, source, {height = 1})
    expect_error("opts.x must be an integer", image.crop, source, {x = 1.5, width = 1, height = 1})
    expect_error("opts.width must be an integer", image.crop, source, {width = 2 ^ 40, height = 1})
    expect_error("multiple of 90", image.rotate, source, 45)
    expect_error("unsupported mode", image.flip, source, "diagonal")
    expect_error("provided together", image.transform, source, {width = 4})
    expect_error("provided together", image.transform, source, {height = 4})
    expect_error("must be a boolean", image.transform, source, {flip_x = 1})
    expect_error("must be a boolean", image.transform, source, {flip_y = "yes"})
    expect_error("multiple of 90", image.transform, source, {rotate = 30})
    for _, format in ipairs({image.JPEG, image.YUYV, 99}) do
        expect_error("decoded RGB, RGBA or gray", image.transform, source, {format = format})
    end

    -- Fusing a format change must preserve the same pixels as a separate conversion.
    local other, other_fourcc = image.GRAY8, "GREY"
    if bpp == 1 then
        other, other_fourcc = image.RGB565, "RGBP"
    end
    local converted <close> = image.convert(source, other)
    local rotated <close> = image.rotate(converted, 90)
    local flipped <close> = image.flip(converted, "both")
    local turned_other <close> = image.transform(source, {rotate = 90, format = other})
    local flipped_other <close> = image.transform(source, {flip_x = true, flip_y = true, format = other})
    expect(turned_other, rotated:data(), H, W, other_fourcc, fourcc .. " rotate and convert")
    expect(flipped_other, flipped:data(), W, H, other_fourcc, fourcc .. " flip and convert")
    assert(source:data() == data, fourcc .. ": source changed")
end

-- Luma is already present in each packed YUV pair, including across processing spans.
for _, format in ipairs({"YUYV", "UYVY"}) do
    local src <close> = probe.pattern(66, 65, format)
    local gray <close> = image.convert(src, image.GRAY8)
    local data, samples = src:data(), gray:data()
    local offset = format == "YUYV" and 1 or 2
    for i = 1, #samples do
        assert(samples:byte(i) == data:byte((i - 1) * 2 + offset), format .. " luma")
    end
    local out <close> = image.transform(src, {
        crop = {x = 3, y = 2, width = 57, height = 55}, rotate = 90, flip_y = true, format = image.GRAY8,
    })
    local want, ow, oh = reference(samples, 66, 1, 3, 2, 57, 55, 90, false, true)
    expect(out, want, ow, oh, "GREY", format .. " luma transform")
end

-- An explicit 565 target can use the PPA; odd crops default to full RGB precision.
do
    local yuyv <close> = probe.pattern(16, 8, "YUYV")
    local even_out <close> = image.transform(yuyv, {
        crop = {x = 2, y = 2, width = 8, height = 4},
        width = 4,
        height = 2,
        rotate = 180,
        flip_x = true,
        format = image.RGB565,
        filter = "bilinear",
    })
    local even_info = even_out:info()
    assert(even_info.valid and even_info.width == 4 and even_info.height == 2 and even_info.pixel_format == "RGBP")

    local odd_out <close> = image.transform(yuyv, {
        crop = {x = 1, y = 1, width = 7, height = 5},
        rotate = 90,
        flip_y = true,
    })
    local odd_info = odd_out:info()
    assert(odd_info.valid and odd_info.width == 5 and odd_info.height == 7 and odd_info.pixel_format == "RGB3")
end

return true
