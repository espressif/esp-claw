-- Run from the repository root using Lua 5.4. The worker and recovery code are the shipped scripts.
local scripts = "application/edge_agent/fatfs_image/system/apps/app_store/scripts/"
local id = "0000000000000011"
local cache = "/data/cache/app_store"
local stage = cache .. "/staging/" .. id
local marker = cache .. "/commit-" .. id .. ".json"
local files, objects, phase, actual, job_status, paused, cancelled, revision_error
local messages = {}
local json = {
    encode = function(value) objects[#objects+1] = value; return tostring(#objects) end,
    decode = function(value) return assert(objects[tonumber(value)]) end,
}
local storage = {
    get_root_dir = function() return "/data" end,
    join_path = function(...) return table.concat({...}, "/") end,
    exists = function(path) return files[path] ~= nil end,
    mkdir = function(path) files[path] = true end,
    get_free_space = function() return {free=1048576} end,
    remove_tree = function(path)
        for key in pairs(files) do
            if key == path or key:sub(1,#path+1) == path .. "/" then files[key] = nil end
        end
        return true
    end,
    listdir = function(path)
        local entries = {}
        for key,v in pairs(files) do
            if key:sub(1,#path+1) == path .. "/" then
                local name = key:sub(#path+2)
                if not name:find("/",1,true) then entries[#entries+1] = {name=name,type=v==true and "dir" or "file"} end
            end
        end
        return entries
    end,
}
-- The scripts reach file contents only through io.open, os.remove and os.rename.
io.open = function(path, mode)
    if mode ~= "wb" and files[path] == nil then return nil, path .. ": No such file or directory", 2 end
    local chunks = {}
    local file = {
        read = function() return files[path] end,
        write = function(self, ...) for _, chunk in ipairs({...}) do chunks[#chunks+1] = chunk end; return self end,
        close = function() if mode == "wb" then files[path] = table.concat(chunks) end; return true end,
    }
    return setmetatable(file, {__close = file.close})
end
os.remove = function(path)
    if files[path] == nil then return nil, path .. ": No such file or directory", 2 end
    files[path] = nil
    return true
end
os.rename = function(a, b)
    if files[a] == nil or files[b] ~= nil then return nil, a .. ": rename failed", 17 end
    files[b], files[a] = files[a], nil
    return true
end
local thread = {ipc = {
    cancel_requested = function() return cancelled end,
    report_progress = function(value) messages[#messages+1] = value; return true end,
}, get = function() if job_status then return {status=job_status} end; return nil,{code="not_found"} end}
local ticks=0
thread.benchmark={clock_us=function() ticks=ticks+100; return ticks end}
local app = {
    staged_revision = function() return "revision-B" end,
    revision = function()
        if revision_error then return nil,{code="revision_failed"} end
        if actual then return actual end
        return nil,{code="not_found"}
    end,
    install_staged = function(app_id)
        assert(app_id=="demo" and json.decode(files[marker]).revision=="revision-B")
        if phase=="before_commit" then coroutine.yield("before_commit") end
        actual = "revision-B"
        storage.remove_tree(stage)
        if phase=="after_commit" then coroutine.yield("after_commit") end
        return actual
    end,
}
local requests = 0
local http = {request = function(req)
    requests = requests + 1
    if phase=="http_error" then return {status=503} end
    if not req.output_path then
        return {status=200,body=json.encode({kind="app",name="demo",files={"launcher.json","main.lua"}})}
    end
    files[req.output_path] = req.output_path == stage .. "/launcher.json" and
        json.encode({id="demo",schema_version=1,entry="main.lua"}) or "return true"
    if phase=="cancel_download" then cancelled=true end
    return {status=200}
end}
package.loaded.storage,package.loaded.json,package.loaded.thread,package.loaded.app,package.loaded.http = storage,json,thread,app,http
package.loaded.runtime={context=function() return {job_id=id} end}
local recovery = assert(loadfile(scripts .. "store_recovery.lua"))()
local function run(which)
    phase, files, objects, messages = which, {}, {}, {}
    actual, paused, cancelled, revision_error, job_status = nil, nil, false, false, "running"
    args={action="install",id="demo",server="http://fixture"}
    local worker=coroutine.create(assert(loadfile(scripts .. "store_worker.lua")))
    local ok, value, detail=coroutine.resume(worker)
    assert(ok, value)
    if coroutine.status(worker)=="suspended" then
        paused=worker
    else
        job_status=value and "done" or "failed"
    end
    return value,detail
end

local result=assert(run("normal"))
assert(result.revision==actual and #messages>=3 and not files[stage] and files[marker])
assert(result.timing.http_us==300 and result.timing.commit_us==100)
assert(recovery.reopen() and not files[marker])
requests=0
local _,err=run("http_error")
-- A failed request is reported, never retried.
assert(err.code=="store_failed" and err.message:find("503",1,true) and not actual and requests==1)
_,err=run("cancel_download")
assert(err.code=="cancelled" and not files[stage] and not files[marker] and not actual)

for _,point in ipairs({"before_commit","after_commit"}) do
    assert(run(point)==point and paused)
    if point=="before_commit" then
        assert(not recovery.reopen() and files[stage] and files[marker])
        actual="previous-revision"
    end
    assert(coroutine.close(paused))
    job_status="stopped"
    revision_error=true
    assert(not recovery.reopen() and files[marker])
    revision_error=false
    assert(recovery.reopen()==(point=="after_commit"))
    assert(not files[stage] and not files[marker])
end
files[marker..".tmp"]="incomplete"
assert(not recovery.reopen() and not files[marker..".tmp"])
print("App Store worker, cancellation and interrupted commit recovery passed")
