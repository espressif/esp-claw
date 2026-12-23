local SIDE = 240
local MAX_NAME_BYTES = 63 -- Reserve one byte for NUL in SYSTEM_UI_THEME_NAME_CAPACITY.
local BACKGROUND = "background.png"
local DEFAULT_PALETTE = { background = "#102434", text = "#FFFFFF", muted = "#CDE5F0" }
local SOURCE_SUFFIX = { ["image/jpeg"] = ".jpg", ["image/png"] = ".png" }

local function fail(code, message)
    return nil, { code = code, message = message }
end

if type(args) ~= "table" then return fail("invalid_args", "请提供主题参数") end
local modules = {}
for _, name in ipairs({ "system", "storage", "image", "json", args.prompt and "image_gen" or nil }) do
    local ok, mod = pcall(require, name)
    if not ok then return fail("module_unavailable", "无法加载模块：" .. name) end
    modules[name] = mod
end
local theme, storage, image, json = modules.system.theme, modules.storage, modules.image, modules.json
if not theme then return fail("unsupported", "设备不支持 Lua 主题管理") end

local function nonempty(value)
    return type(value) == "string" and value:find("%S") and not value:find("%z")
end

local function manifest(opts)
    local id = opts.id
    if type(id) ~= "string" or #id > 31 or not id:match("^[a-z0-9][a-z0-9_-]*$") then
        return fail("invalid_args", "主题 ID 须为 1–31 位小写字母、数字、下划线或短横线，以字母或数字开头")
    end
    if id == "classic" or id == "clock" then return fail("conflict", "系统保留主题 ID：" .. id) end
    if not nonempty(opts.name) or #opts.name > MAX_NAME_BYTES then
        return fail("invalid_args", "主题名称须为 1–63 个 UTF-8 字节")
    end
    if opts.apply ~= nil and type(opts.apply) ~= "boolean" then return fail("invalid_args", "apply 须为布尔值") end
    if (opts.prompt == nil) == (opts.source_path == nil) or not nonempty(opts.prompt or opts.source_path) then
        return fail("invalid_args", "请提供 prompt 或 source_path，二选一")
    end
    if opts.palette ~= nil and type(opts.palette) ~= "table" then return fail("invalid_args", "palette 须为对象") end
    local palette = {}
    for key, default in pairs(DEFAULT_PALETTE) do
        local color = opts.palette and opts.palette[key]
        if color == nil then color = default end
        if type(color) ~= "string" or not color:match("^#%x%x%x%x%x%x$") then
            return fail("invalid_args", "palette." .. key .. " 须为 #RRGGBB")
        end
        palette[key] = color
    end
    local data = json.encode({ version = 1, id = id, name = opts.name, template = "scene",
                               palette = palette, assets = { background = BACKGROUND } })
    if #data > 4096 then return fail("invalid_args", "主题清单超过 4 KiB，请缩短名称") end
    return { json = data, background = tonumber(palette.background:sub(2), 16) }
end

local function unused(path)
    local entry, err = storage.stat(path)
    if entry then return fail("conflict", "路径已存在：" .. path) end
    if err.code ~= "ENOENT" then return nil, err end
    return true
end

-- Only job-private paths are eligible for cleanup, including on cancellation.
local function cleanup(tmp, cause)
    if not tmp.path then return end
    local ok, err = storage.remove_tree(tmp.path)
    if not ok and not cause then error(err.message, 0) end
end

local function temporary(path)
    local ok, err = unused(path)
    if not ok then return nil, err end
    return setmetatable({ path = path }, { __close = cleanup })
end

local function generate(gen, prompt, dir)
    -- The worker can still be cleaning up its sibling file after cancellation.
    local raw <close>, err = temporary(dir .. ".raw")
    if not raw then return nil, err end
    local result, gen_err = gen.generate({
        prompt = prompt, output_path = raw.path, size = "1024x1024", format = "jpeg", timeout_ms = 120000,
    })
    if not result then return nil, gen_err end
    -- The decoder selects by suffix, but providers may ignore the requested format.
    local suffix = SOURCE_SUFFIX[result.mime_type]
    if not suffix then return fail("unsupported", "不支持的生成图片类型：" .. result.mime_type) end
    local source = storage.join_path(dir, "source" .. suffix)
    local moved, msg = os.rename(raw.path, source)
    if not moved then return fail("write_failed", msg) end
    raw.path = nil
    return source
end

local function prepare_background(path, background)
    local src <close> = image.load_file(path)
    local info = src:info()
    local side = math.min(info.width, info.height)
    return image.transform(src, {
        crop = { x = (info.width - side) // 2, y = (info.height - side) // 2, width = side, height = side },
        width = SIDE, height = SIDE, format = image.RGB565, background = background, dither = true,
    })
end

local function install(opts, dir, dest, data, gen)
    local source, err = opts.source_path
    if gen then
        source, err = generate(gen, opts.prompt, dir)
        if not source then return nil, err end
    elseif source:sub(1, 1) ~= "/" then
        source = storage.join_path(storage.get_root_dir(), source)
    end
    local ok, result = pcall(prepare_background, source, data.background)
    if not ok then return fail("invalid_image", "无法读取或缩放图片：" .. tostring(result)) end
    local frame <close> = result
    if gen then
        local removed, msg = os.remove(source)
        if not removed then return fail("write_failed", msg) end
    end
    local saved, save_err = image.save_file(storage.join_path(dir, BACKGROUND), frame)
    if not saved then return nil, save_err end
    local file <close>, msg = io.open(storage.join_path(dir, "theme.json"), "wb")
    if not file then return fail("write_failed", msg) end
    local written, write_err = file:write(data.json)
    if not written then return fail("write_failed", write_err) end
    local closed, close_err = file:close()
    if not closed then return fail("write_failed", close_err) end

    -- Publish the whole package in one rename. FAT also refuses an occupied target.
    local free, conflict = unused(dest)
    if not free then return nil, conflict end
    local moved, move_err = os.rename(dir, dest)
    if not moved then return fail("write_failed", move_err) end
    return true
end

local data, err = manifest(args)
if not data then return nil, err end
-- A clock-only panel cannot display a scene. Check before spending an image request.
local themes, list_err = theme.list()
if not themes then return nil, list_err end
if #themes == 1 and themes[1].id == "clock" then
    return fail("unsupported", "当前屏幕仅支持时钟桌面，无法使用场景主题")
end
-- Even a damaged SYSTEM manifest shadows a DATA package with the same ID.
local available, reserved = unused(storage.join_path("/system/themes", args.id, "theme.json"))
if not available then return nil, reserved end
local root = storage.join_path(storage.get_root_dir(), "themes")
local dest = storage.join_path(root, args.id)
local free, conflict = unused(dest)
if not free then return nil, conflict end
local gen = modules.image_gen
if gen then
    local info = gen.info()
    if not info.configured then return fail("not_configured", "请先配置图像生成模型，或提供本地图片") end
    if info.busy then return fail("busy", "图像生成模型正在使用中") end
end

-- A leading underscore keeps the staging directory out of the theme catalog.
local stage <close>, stage_err = temporary(storage.join_path(root, "_new_" .. require("runtime").context().job_id))
if not stage then return nil, stage_err end
local made, mkdir_err = storage.mkdir(stage.path)
if not made then return nil, mkdir_err end
local installed, install_err = install(args, stage.path, dest, data, gen)
if not installed then return nil, install_err end
stage.path = nil

-- Do not remove a complete package if applying it fails or is interrupted.
if args.apply ~= false then
    local applied, apply_err = theme.apply(args.id)
    if not applied then
        apply_err.installed, apply_err.id = true, args.id
        return nil, apply_err
    end
end
return { id = args.id, name = args.name, installed = true, applied = args.apply ~= false }
