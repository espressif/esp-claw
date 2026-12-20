-- --------------------------------------------------------------
-- Capture one JPEG still from the board camera.
-- --------------------------------------------------------------

-- 1. Requires
local arg_schema = require("arg_schema")
local camera = require("camera")
local image = require("image")
local storage = require("storage")

-- 2. Constants
local DEFAULT_FILENAME = "capture.jpg"
local DEFAULT_DIR = ""
local DEFAULT_TIMEOUT_MS = 3000
local DEFAULT_SKIP_FRAMES = 3
-- MIPI-CSI with driver backup buffer disabled requires count > 1.
local BUFFERS_DEFAULT = 1
local BUFFERS_MIPI_CSI = 2

-- 3. Args
local function raw_arg(name, default)
  if type(args) == "table" and args[name] ~= nil then
    return args[name]
  end
  return default
end

local ARG_SCHEMA = {
  timeout_ms = arg_schema.int({ default = DEFAULT_TIMEOUT_MS, min = 0 }),
  skip_frames = arg_schema.int({ default = DEFAULT_SKIP_FRAMES, min = 0, max = 16 }),
}

local ctx = arg_schema.parse(args, ARG_SCHEMA)
ctx.filename = raw_arg("filename", DEFAULT_FILENAME)
ctx.dir = raw_arg("dir", DEFAULT_DIR)

-- 4. Validation
local function has_jpeg_suffix(path)
  local lower = string.lower(path)
  return string.sub(lower, -4) == ".jpg" or string.sub(lower, -5) == ".jpeg"
end

local function reject_path_part(name, value)
  if type(value) ~= "string" then
    error(name .. " must be a string")
  end
  if string.find(value, "%.%.", 1, false) then
    error(name .. " must not contain '..'")
  end
end

local function validate_filename(filename)
  reject_path_part("filename", filename)
  if filename == "" then
    error("filename must not be empty")
  end
  if string.find(filename, "/", 1, true) or string.find(filename, "\\", 1, true) then
    error("filename must not contain path separators")
  end
  if not has_jpeg_suffix(filename) then
    error("filename must end with .jpg or .jpeg")
  end
end

local function validate_dir(dir)
  reject_path_part("dir", dir)
  if string.find(dir, "/", 1, true) or string.find(dir, "\\", 1, true) then
    error("dir must be a single directory name under the storage root")
  end
end

local function build_save_path()
  validate_filename(ctx.filename)
  validate_dir(ctx.dir)

  local root = storage.get_root_dir()
  if ctx.dir == "" then
    return storage.join_path(root, ctx.filename)
  end

  local dir_path = storage.join_path(root, ctx.dir)
  if not storage.exists(dir_path) then
    storage.mkdir(dir_path)
  end
  return storage.join_path(dir_path, ctx.filename)
end

-- 5. Run
local function run()
  local camera_devices = camera.list_devices()
  if #camera_devices == 0 then
    error("no capture video device available")
  end

  local device = camera_devices[1]
  local buffers = (device.source == "mipi_csi") and BUFFERS_MIPI_CSI or BUFFERS_DEFAULT
  local save_path = build_save_path()
  local cam <close>, open_err = camera.open(device.path, {
    buffers = buffers,
    settle = ctx.skip_frames,
  })
  if not cam then
    error("camera.open failed: " .. tostring(open_err and open_err.message or open_err))
  end

  local info = cam:info()
  print(string.format(
    "[take_picture] camera stream: %dx%d format=%s source=%s buffers=%d",
    info.width, info.height, tostring(info.format), tostring(device.source), buffers
  ))

  local frame <close>, read_err = cam:read(ctx.timeout_ms)
  if not frame then
    error("cam:read failed: " .. tostring(read_err and read_err.message or read_err))
  end

  local frame_info = frame:info()
  local saved, save_err = image.save_file(save_path, frame)
  if not saved then
    error("image.save_file failed: " .. tostring(save_err and save_err.message))
  end

  local saved_info, stat_err = storage.stat(save_path)
  if not saved_info then
    error("storage.stat failed after save: " .. tostring(stat_err))
  end

  print(string.format(
    "[take_picture] saved: path=%s bytes=%d frame=%dx%d format=%s timestamp_us=%d",
    save_path,
    saved_info.size,
    frame_info.width,
    frame_info.height,
    tostring(frame_info.pixel_format),
    frame_info.timestamp_us
  ))
end

-- 6. Epilogue
local ok, err = xpcall(run, tostring)
if not ok then
  print("[take_picture] ERROR: " .. tostring(err))
  error(err)
end
