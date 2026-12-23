local image = require("image")
local runtime = require("runtime")
local storage = require("storage")

local function hex(text)
    return (text:gsub("%s+", ""):gsub("%x%x", function(byte)
        return string.char(tonumber(byte, 16))
    end))
end

-- Independent PNG fixtures generated with Python struct and zlib.
local palette = hex [[
    89504e470d0a1a0a0000000d49484452000000040000000102030000008452e75e
    0000000c504c5445112233445566778899aabbcc9f4b06040000000474524e53
    0055aaffa00e312f0000000a4944415478da63900600001d001c237c8fac
    0000000049454e44ae426082
]]
local gray16 = hex [[
    89504e470d0a1a0a0000000d49484452000000030000000110000000006e1b972b
    0000000f4944415478da6360606860f8ff1f000504027f5afbf7a70000000049454e44ae426082
]]
local gray2 = hex [[
    89504e470d0a1a0a0000000d494844520000000400000001020000000096e748b0
    0000000a4944415478da63900600001d001c237c8fac0000000049454e44ae426082
]]
local gray_alpha = hex [[
    89504e470d0a1a0a0000000d49484452000000020000000108040000005e2bb701
    0000000d4944415478da635061c8af000001eb010c3ab705430000000049454e44ae426082
]]
local interlaced = hex [[
    89504e470d0a1a0a0000000d4948445200000004000000040806000001def6aee8
    000000504944415478da6360f8cfcec0a0709f9381a1a19e9f6141bc200383c07b8e7a83f35
    cf50c13f205ea37f80bd53338ece7660858cf539f309f97a1a09faf9ee180bd30c3057d91fa0
    7f2a20c1ff8c5ea01be8314d1db0e2bee0000000049454e44ae426082
]]
local oversized_axis = hex [[
    89504e470d0a1a0a0000000d494844520000100100000001010000000099983def
    0000000e4944415478da63601805231b00000202000178fdf7930000000049454e44ae426082
]]
local oversized_pixels = hex [[
    89504e470d0a1a0a0000000d49484452000008000000040001000000005d7c84e9
    000001154944415478daedc13101000000c2a0f54fed610da0
]] .. ("\0"):rep(255) .. hex "6e043c0001b88987030000000049454e44ae426082"

local dir = storage.join_path(storage.get_root_dir(), "image-png-" .. runtime.context().job_id)
assert(storage.mkdir(dir))
local input = storage.join_path(dir, "input.PNG")
local output = storage.join_path(dir, "output.pNg")

local function read_file(path)
    local file <close> = assert(io.open(path, "rb"))
    return file:read("a")
end

local function write_file(path, bytes)
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write(bytes) and file:close())
end

local function expect_error(message, fn, ...)
    local ok, err = pcall(fn, ...)
    assert(not ok and tostring(err):find(message, 1, true), tostring(err))
end

local function check_frame(frame, width, height, expected)
    local info = frame:info()
    local formats = { [1] = "GREY", [3] = "RGB3", [4] = "RGBA" }
    assert(info.valid and info.pixel_format == formats[#expected // (width * height)])
    assert(info.width == width and info.height == height and info.bytes == #expected)
    assert(frame:data() == expected, info.pixel_format .. " pixel mismatch")
end

local function check_png(bytes, width, height, expected)
    write_file(input, bytes)
    local frame <close> = image.load_file(input)
    check_frame(frame, width, height, expected)
end

local ok, err = pcall(function()
    check_png(palette, 4, 1, hex "1122330044556655778899aaaabbccff")
    do
        local src <close> = image.load_file(input)
        -- The hidden color of the transparent first texel must not tint its neighbor.
        local scaled <close> = image.resize(src, {width = 8, height = 1})
        assert(scaled:data():sub(5, 8) == hex "4455662b", "transparent edge color")
        local matte <close> = image.convert(src, image.RGB888, {background = 0x102030})
        check_frame(matte, 4, 1, hex "102030213242556576aabbcc")
        local fused <close> = image.transform(src, {width = 8, height = 1, format = image.RGB888, background = 0x102030})
        local staged <close> = image.convert(scaled, image.RGB888, {background = 0x102030})
        check_frame(fused, 8, 1, staged:data())
        expect_error("requires background", image.convert, src, image.RGB565)
        expect_error("requires background", image.transform, src, {format = image.GRAY8})
        expect_error("dither requires", image.convert, src, image.RGB888, {background = 0, dither = true})
    end
    check_png(gray16, 3, 1, hex "0080ff")
    do
        -- A midtone should cover adjacent quantization levels without altering the source.
        local gray <close> = image.load_file(input)
        local tile <close> = image.transform(gray, {crop = {x = 1, width = 1, height = 1}, width = 4, height = 4, filter = "nearest"})
        local plain <close> = image.convert(tile, image.RGB565)
        local dithered <close> = image.convert(tile, image.RGB565, {dither = true})
        local plain_again <close> = image.convert(tile, image.RGB565)
        assert(plain:data() ~= dithered:data() and plain:data() == plain_again:data())
        check_frame(tile, 4, 4, string.char(128):rep(16))
    end
    check_png(gray2, 4, 1, hex "0055aaff")
    check_png(gray_alpha, 2, 1, hex "242424006f6f6f78")

    local pixels = {}
    for i = 0, 15 do
        pixels[#pixels + 1] = string.char(i * 16, 255 - i * 16, 7 + i, i % 2 * 127)
    end
    local expected = table.concat(pixels)
    check_png(interlaced, 4, 4, expected)

    local frame <close> = image.load_file(input)
    local resized <close> = image.resize(frame, {width = 2, height = 2})
    assert(resized:info().pixel_format == "RGBA" and resized:info().bytes == 16)
    local saved = assert(image.save_file(output, frame))
    assert(saved.mime_type == "image/png" and saved.width == 4 and saved.height == 4)
    local encoded = read_file(output)
    assert(#encoded == saved.bytes and encoded:sub(1, 8) == hex "89504e470d0a1a0a")
    local decoded <close> = image.load_file(output)
    check_frame(decoded, 4, 4, expected)
    for _, level in ipairs({0, 9}) do
        assert(image.save_file(output, frame, {compression = level}))
        local restored <close> = image.load_file(output)
        check_frame(restored, 4, 4, expected)
    end

    -- Saving again replaces the existing file.
    local bgr <close> = image.convert(decoded, image.BGR888, {background = 0})
    assert(image.save_file(output, bgr))
    local bgr_decoded <close> = image.load_file(output)
    local opaque <close> = image.convert(decoded, image.RGB888, {background = 0})
    check_frame(bgr_decoded, 4, 4, opaque:data())
    -- A derived view must not read the original color cache when converted back.
    local gray <close> = image.convert(bgr_decoded, image.GRAY8)
    local restored <close> = image.convert(gray, image.RGB888)
    check_frame(restored, 4, 4, (gray:data():gsub(".", "%0%0%0")))

    local jpeg_output = storage.join_path(dir, "output.JPEG")
    local jpeg = assert(image.save_file(jpeg_output, bgr))
    local jpeg_bytes = read_file(jpeg_output)
    assert(jpeg.mime_type == "image/jpeg" and #jpeg_bytes == jpeg.bytes)
    assert(jpeg_bytes:sub(1, 2) == "\255\216" and jpeg_bytes:sub(-2) == "\255\217")
    assert(image.save_file(jpeg_output, decoded, {background = 0}))
    assert(read_file(jpeg_output) == jpeg_bytes, "JPEG matte differs from precomposited pixels")

    expect_error("not readable", image.load_file, input .. "\0suffix")
    expect_error("not readable", image.load_file, "/outside-data/image.png")
    local function expect_save_error(code, path, source, opts)
        local result, detail = image.save_file(path, source, opts)
        assert(result == nil and detail.code == code, tostring(detail and detail.code))
    end
    expect_save_error("invalid_args", jpeg_output, frame)
    expect_save_error("invalid_args", jpeg_output, opaque, {compression = 3})
    expect_save_error("invalid_args", output, frame, {background = 0})
    expect_save_error("invalid_args", output, frame, {compression = 10})
    assert(read_file(jpeg_output) == jpeg_bytes, "invalid options must not overwrite the file")
    expect_save_error("path_denied", "/system/image.png", frame)
    expect_save_error("invalid_args", storage.join_path(dir, "image.bmp"), frame)
    local released <close> = image.load_file(input)
    released:release()
    expect_save_error("invalid_state", output, released)

    local corrupt_crc = interlaced:sub(1, -2) .. string.char(interlaced:byte(-1) ~ 1)
    for _, invalid in ipairs({"invalid PNG", interlaced:sub(1, -8), corrupt_crc, oversized_axis, oversized_pixels}) do
        write_file(input, invalid)
        expect_error("PNG decode failed", image.load_file, input)
    end
end)

assert(storage.remove_tree(dir))
assert(ok, err)
print("[image_png_roundtrip] PASS")
