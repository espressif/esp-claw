-- Load an image file, apply a single-pass crop/resize/rotate/mirror transform,
-- and save the resulting frame to disk.
--
-- Optional args (table):
--   input    (string)  source image path (default: <storage_root>/input.png)
--   output   (string)  destination path (default: <storage_root>/transformed.png)
--   crop     (table)   optional { x?, y?, width, height } crop rectangle
--   width    (number)  target width after rotation (paired with height)
--   height   (number)  target height after rotation (paired with width)
--   rotate   (number)  clockwise rotation in 90-degree steps (default: 0)
--   flip_x   (boolean) horizontal flip in output space (default: false)
--   flip_y   (boolean) vertical flip in output space (default: false)
--   filter   (string)  "nearest" or "bilinear" (default: "bilinear")
--   background (number) 0xRRGGBB for saving a transparent image as JPEG
--   compression (number) PNG compression level, 0 to 9 (default: 3)

local image = require("image")
local storage = require("storage")

local opts = type(args) == "table" and args or {}
local root = storage.get_root_dir()
local input_path = opts.input or storage.join_path(root, "input.png")
local output_path = opts.output or storage.join_path(root, "transformed.png")

local src <close> = assert(image.load_file(input_path))
local src_info = src:info()

local transform_opts = {
    crop = opts.crop,
    rotate = opts.rotate or 0,
    width = opts.width,
    height = opts.height,
    flip_x = opts.flip_x == true,
    flip_y = opts.flip_y == true,
    filter = opts.filter or "bilinear",
}

local out <close> = assert(image.transform(src, transform_opts))
local saved, save_err = image.save_file(output_path, out, { background = opts.background, compression = opts.compression })
if not saved then
    error(string.format("image.save_file failed for %s: %s (%s)",
        tostring(output_path),
        tostring(save_err and save_err.message or save_err),
        tostring(save_err and save_err.code or "error")))
end

return {
    input = input_path,
    output = saved.path,
    source = { width = src_info.width, height = src_info.height, format = src_info.pixel_format },
    saved = saved,
}
