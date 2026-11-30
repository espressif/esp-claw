local app, storage = require("app"), require("storage")
local thread, json = require("thread"), require("json")
local cache = storage.join_path(storage.get_root_dir(), "cache", "app_store")
local function finished(id)
    local job, err = thread.get(id)
    if not job then return type(err) == "table" and err.code == "not_found" end
    return job.status == "done" or job.status == "failed" or job.status == "stopped" or job.status == "timeout"
end

local function reconcile(job_id)
    local path = cache .. "/commit-" .. job_id .. ".json"
    if not storage.exists(path) then return false end
    local ok, intent = pcall(function()
        local file <close> = assert(io.open(path, "rb"))
        return json.decode(file:read("a"))
    end)
    if not ok or type(intent) ~= "table" or type(intent.id) ~= "string" or type(intent.revision) ~= "string" then
        return false
    end
    local revision, err = app.revision(intent.id)
    if not revision and (not err or err.code ~= "not_found") then return false end
    local committed = revision == intent.revision
    if committed or finished(job_id) then os.remove(path) end
    return committed
end

local function reopen()
    local staging = storage.join_path(cache, "staging")
    if storage.exists(staging) then
        for _, entry in ipairs(storage.listdir(staging)) do
            if entry.type == "dir" and #entry.name == 16 and entry.name:match("^%x+$") and finished(entry.name) then
                storage.remove_tree(storage.join_path(staging, entry.name))
            end
        end
    end
    local committed = false
    for _, entry in ipairs(storage.listdir(cache)) do
        local id = entry.name:match("^commit%-(%x+)%.json$")
        local temp = entry.name:match("^commit%-(%x+)%.json%.tmp$")
        if id and #id == 16 and reconcile(id) then committed = true end
        if temp and #temp == 16 and finished(temp) then os.remove(storage.join_path(cache, entry.name)) end
    end
    return committed
end

return {reopen = reopen, reconcile = reconcile}
