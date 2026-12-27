-- Small, single-writer JSON files for the running App.
local app, storage, json = require("app"), require("storage"), require("json")
local MAX_BYTES = 32 * 1024
local M = {}
-- Remember the last usable source per file in this VM, never the payload.
local sources = {}

local function failure(code, message)
    return nil, {code = code, message = message}
end

function M.dir()
    local id = app.id()
    if not id then return failure("not_app", "App identity required") end
    return storage.join_path(storage.get_root_dir(), "app_data", id)
end

local function resolve(name)
    if name == nil then name = "data" end
    assert(type(name) == "string" and #name <= 63 and name:match("^[A-Za-z0-9_-]+$"), "invalid file name")
    local dir, err = M.dir()
    if not dir then return nil, err end
    return storage.join_path(dir, name .. ".json"), dir
end

local function read(path)
    local info, err = storage.stat(path)
    if not info then return nil, err end
    if info.type ~= "file" then return failure("io_error", "Expected a file: " .. path) end
    if type(info.size) ~= "number" or info.size > MAX_BYTES then
        return failure("too_large", path)
    end
    if info.size == 0 then return failure("corrupt", path) end
    local file <close>, msg = io.open(path, "rb")
    if not file then return failure("io_error", msg) end
    local text, reason = file:read(info.size)
    if not text or #text ~= info.size then return failure("io_error", reason or "Short read: " .. path) end
    local closed, close_error = file:close()
    if not closed then return failure("io_error", close_error) end
    local ok, data = pcall(json.decode, text)
    -- Only parser errors justify falling back to older data, not VM failures.
    if not ok and not tostring(data):find("json.decode:", 1, true) then
        return failure("decode_failed", tostring(data))
    end
    if not ok or type(data) ~= "table" then return failure("corrupt", path) end
    return data
end

local function recover(path)
    local primary, err = read(path)
    if primary then return primary, "main" end
    if err.code ~= "ENOENT" and err.code ~= "corrupt" then return nil, err end

    local backup, backup_err = read(path .. ".bak")
    if backup then return backup, err.code == "corrupt" and "corrupt" or "backup" end
    if backup_err.code ~= "ENOENT" then return nil, backup_err end
    if err.code == "corrupt" then return nil, err end

    -- Only an interrupted first save can leave a temporary file alone.
    local temp, temp_err = read(path .. ".tmp")
    if temp then return temp, "temp" end
    if temp_err.code ~= "ENOENT" then return nil, temp_err end
    return {}, "new"
end

function M.load(name)
    local path, err = resolve(name)
    if not path then return nil, err end
    sources[path] = nil
    local data, source = recover(path)
    if not data then return nil, source end
    sources[path] = source
    return data
end

local function write_temp(path, text)
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write(text))
    assert(file:close())
end

-- FAT cannot rename over an existing file. Never rotate a bad primary into the good backup.
local function commit(path, text)
    local temp, backup = path .. ".tmp", path .. ".bak"
    if sources[path] == "temp" then
        assert(os.rename(temp, path))
        sources[path] = "main"
    end
    write_temp(temp, text)
    local previous
    if sources[path] == "main" or sources[path] == "corrupt" then
        previous = sources[path] == "main" and backup or path .. ".corrupt"
        local info, err = storage.stat(previous)
        if info then
            assert(previous == backup and info.type == "file", "Cannot replace " .. previous)
            assert(os.remove(previous))
        elseif err.code ~= "ENOENT" then
            error(err.message)
        end
        assert(os.rename(path, previous))
    end
    local ok, err = os.rename(temp, path)
    if not ok then
        if previous and not os.rename(previous, path) then sources[path] = "backup" end
        error(err)
    end
    sources[path] = "main"
end

function M.save(data, name)
    local path, dir = resolve(name)
    if not path then return nil, dir end
    if not sources[path] then return failure("not_loaded", "Load this file successfully before saving") end
    if type(data) ~= "table" then return failure("invalid_data", "Expected a table") end
    local ok, text = pcall(json.encode, data)
    if not ok then return failure("invalid_data", text) end
    if #text > MAX_BYTES then return failure("too_large", path) end
    local ready, err = storage.mkdir(dir)
    if not ready then return nil, err end
    local saved, reason = pcall(commit, path, text)
    if not saved then
        if sources[path] ~= "temp" then os.remove(path .. ".tmp") end
        return failure("io_error", reason)
    end
    return true
end

return M
