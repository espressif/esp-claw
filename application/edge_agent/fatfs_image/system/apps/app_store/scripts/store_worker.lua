local storage = require("storage")
local json = require("json")
local http = require("http")
local app = require("app")
local thread = require("thread")
local a = assert(args, "missing store task")
local root = storage.get_root_dir()
local cache = storage.join_path(root, "cache", "app_store")
local job_id = assert(require("runtime").context().job_id)
local stage = storage.join_path(cache, "staging", job_id)
local intent = cache .. "/commit-" .. job_id .. ".json"
local clock = thread.benchmark and thread.benchmark.clock_us
local timing = clock and {http_us = 0, commit_us = 0}

local function tr(en, zh)
    return a.language == "zh" and zh or en
end

local function mkdir(path)
    local current = root
    assert(path == root or path:sub(1, #root + 1) == root .. "/", "directory must be under DATA")
    for part in path:sub(#root + 2):gmatch("[^/]+") do
        current = current .. "/" .. part
        if not storage.exists(current) then storage.mkdir(current) end
    end
end

local function read_file(path)
    local file <close> = assert(io.open(path, "rb"))
    return file:read("a")
end

local function write_file(path, data)
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write(data) and file:close())
end

local function remove_tree(path)
    if not storage.exists(path) then return end
    local ok, err = storage.remove_tree(path)
    if not ok then error(err.message) end
end

local function valid_id(id)
    return type(id) == "string" and #id <= 63 and id:match("^[A-Za-z0-9_-]+$")
end

local function valid_path(path)
    if type(path) ~= "string" or path == "" or path:find("[%c\\:]") or path:sub(1, 1) == "/" or path:sub(-1) == "/" or path:find("//", 1, true) then return false end
    for part in path:gmatch("[^/]+") do if part == "." or part == ".." then return false end end
    return true
end

local function encode(path)
    return (path:gsub("[^%w%-%._~/]", function(char) return string.format("%%%02X", char:byte()) end))
end

local function cancelled()
    if thread.ipc.cancel_requested() then error("Cancelled", 0) end
end

local function progress(text, value)
    assert(thread.ipc.report_progress({ text = text, value = value or 0 }))
end

local function checked(value, err)
    if value == nil then error(err and (err.message or err.code) or "operation failed") end
    return value
end

local function fetch(path, target, limit)
    cancelled()
    local started = clock and clock()
    local response, err = http.request {
        url = a.server .. path, method = "GET", timeout_ms = 20000,
        output_path = target, max_bytes = target and (limit or 10 * 1024 * 1024) or 60000,
    }
    if timing then timing.http_us = timing.http_us + ((clock() - started) & 0x7fffffff) end
    response = checked(response, err)
    if response.status ~= 200 then
        if target then os.remove(target) end
        error("Download failed: " .. path .. " (HTTP " .. response.status .. ")")
    end
    cancelled()
    if not target then return json.decode(response.body) end
end

local function refresh()
    progress(tr("Fetching app catalog", "正在获取应用目录"))
    local entries = fetch("/raw/apps-data.json")
    assert(type(entries) == "table", "invalid catalog")
    local list, seen = {}, {}
    for _, item in ipairs(entries) do
        if type(item) == "table" and item.kind == "app" and valid_id(item.id) and not seen[item.id] then
            assert(type(item.title or item.name or item.id) == "string" and type(item.description or "") == "string", "invalid catalog text")
            assert(item.metadata == nil or type(item.metadata) == "table", "invalid catalog metadata")
            for _, field in ipairs({ "category", "peripherals" }) do
                local values = (item.metadata or {})[field] or {}
                assert(type(values) == "table", "invalid catalog tags")
                for _, value in ipairs(values) do assert(type(value) == "string", "invalid catalog tag") end
            end
            seen[item.id] = true
            list[#list + 1] = { id = item.id, title = item.title or item.name or item.id, description = item.description or "", metadata = item.metadata or {}, totalSize = item.totalSize, icon = item.icon }
        end
    end
    assert(#list > 0, "No App packages in catalog")
    write_file(cache .. "/catalog.tmp", json.encode(list))
    -- FAT rename does not replace an existing destination.
    os.remove(cache .. "/catalog.json")
    assert(os.rename(cache .. "/catalog.tmp", cache .. "/catalog.json"))
    -- Icons are optional; a missing image must not hide the catalog.
    for i, item in ipairs(list) do
        cancelled()
        local target = cache .. "/" .. item.id .. ".jpg"
        if valid_path(item.icon) and not storage.exists(target) then
            progress(tr("Caching icon ", "正在缓存图标 ") .. i .. "/" .. #list)
            local ok, err = pcall(fetch, "/raw/apps/" .. item.id .. "/" .. encode(item.icon), target, 65536)
            if not ok then print("[AppStore] icon " .. item.id .. ": " .. tostring(err)) end
        end
    end
    cancelled()
end

local function install()
    assert(valid_id(a.id) and a.id ~= "app_store", "invalid App id")
    local target = storage.join_path(root, "apps", a.id)
    assert(not storage.exists(target) and not storage.exists("/system/apps/" .. a.id), "App already installed")
    progress(tr("Checking app files", "正在检查应用文件"))
    local meta = fetch("/raw/apps/" .. a.id .. "/_metadata.json")
    assert(type(meta) == "table" and meta.kind == "app" and meta.name == a.id, "App metadata mismatch")
    assert(type(meta.files) == "table" and #meta.files > 0 and #meta.files <= 512, "invalid file list")
    local seen, count = {}, 0
    for key, path in pairs(meta.files) do
        assert(type(key) == "number" and key % 1 == 0 and key >= 1 and key <= #meta.files, "invalid file list")
        assert(valid_path(path) and not seen[path], "unsafe or duplicate file path")
        seen[path], count = true, count + 1
    end
    assert(count == #meta.files and seen["launcher.json"], "missing launcher.json")
    remove_tree(stage)
    local free = storage.get_free_space().free
    assert(free > (tonumber(a.size) or 0) + 65536, "Not enough storage")
    mkdir(stage)
    for i, path in ipairs(meta.files) do
        progress(tr("Downloading ", "正在下载 ") .. i .. "/" .. count, math.floor((i - 1) * 100 / count))
        local file = stage .. "/" .. path
        mkdir(assert(file:match("^(.+)/[^/]+$")))
        fetch("/raw/apps/" .. a.id .. "/" .. encode(path), file)
    end
    local manifest = json.decode(read_file(stage .. "/launcher.json"))
    assert(manifest.schema_version == 1 and manifest.id == a.id and valid_path(manifest.entry) and manifest.entry:match("%.lua$") and seen[manifest.entry], "invalid launcher")
    assert(manifest.icon == nil or (valid_path(manifest.icon) and seen[manifest.icon]), "invalid launcher icon")
    cancelled()
    progress(tr("Publishing app", "正在发布应用"), 100)
    local revision = checked(app.staged_revision())
    write_file(intent .. ".tmp", json.encode({id=a.id, revision=revision}))
    assert(os.rename(intent .. ".tmp", intent))
    cancelled()
    local started = clock and clock()
    local revision, err = app.install_staged(a.id)
    if timing then timing.commit_us = (clock() - started) & 0x7fffffff end
    return checked(revision, err)
end

local function clear_apps()
    local apps = storage.join_path(root, "apps")
    if not storage.exists(apps) then return end
    local ids = {}
    for _, entry in ipairs(storage.listdir(apps)) do
        if entry.type == "dir" and valid_id(entry.name) and entry.name ~= "app_store" then ids[#ids + 1] = entry.name end
    end
    table.sort(ids)
    for i, id in ipairs(ids) do
        cancelled()
        progress(tr("Removing ", "正在删除 ") .. i .. "/" .. #ids, math.floor((i - 1) * 100 / math.max(1, #ids)))
        checked(app.remove(id))
    end
    progress(tr("Apps removed", "应用已清空"), 100)
end

local function run()
    assert(type(a.server) == "string" and a.server:match("^https?://[^/]+$"), "invalid store server")
    mkdir(cache)
    if a.action == "catalog" then refresh()
    elseif a.action == "install" then return install()
    elseif a.action == "clear_apps" then clear_apps()
    elseif a.action == "remove" then
        assert(valid_id(a.id) and a.id ~= "app_store", "invalid App id")
        assert(not storage.exists("/system/apps/" .. a.id), "Built-in App cannot be removed")
        cancelled()
        checked(app.remove(a.id))
    else error("unknown store task") end
end

local ok, result = xpcall(run, tostring)
if not ok then
    if a.action == "install" then
        local cleaned, err = pcall(remove_tree, stage)
        if not cleaned then print("[AppStore] cleanup: " .. tostring(err)) end
        if result == "Cancelled" then os.remove(intent) end
    end
    return nil, {code = result == "Cancelled" and "cancelled" or "store_failed", message = result, timing = timing}
end
return {action = a.action, app_id = a.id, revision = result, timing = timing}
