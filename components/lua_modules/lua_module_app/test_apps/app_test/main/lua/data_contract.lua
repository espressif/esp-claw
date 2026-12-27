local app_data, storage = require("app_data"), require("storage")
local dir = assert(app_data.dir())
assert(dir == storage.join_path(storage.get_root_dir(), "app_data", "data_test"))
assert(not pcall(app_data.load, "../other"))
assert(not pcall(app_data.save, {}, "bad.json"))
local path = storage.join_path(dir, "data.json")
local data, err = app_data.load()
assert(data and not err)

if args.first then
    assert(not next(data) and not storage.exists(dir))
    local ok, reason = app_data.save({}, "extra")
    assert(not ok and reason.code == "not_loaded")
    assert(not next(app_data.load("extra")))
    data.score = 12
    assert(app_data.save(data))
    assert(app_data.save({data = "user field", version = 7}, "extra"))
    data.score = 31
    assert(app_data.save(data))
    return
end

assert(data.score == 31)
do
    local file <close> = assert(io.open(path, "rb"))
    assert(file:read("a") == '{"score":31}')
end
local extra = assert(app_data.load("extra"))
assert(extra.data == "user field" and extra.version == 7)
assert(not app_data.save({large = string.rep("x", 32768)}))
assert(app_data.load("data").score == 31)

-- An invalid primary must not displace the last usable backup on the next save.
do
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write("{"))
end
assert(app_data.load().score == 12)
assert(app_data.save({score = 44}))
assert(storage.exists(path .. ".corrupt"))
assert(os.rename(path, path .. ".tmp"))
assert(app_data.load().score == 12)
assert(os.remove(path .. ".bak"))
assert(app_data.load().score == 44)
assert(app_data.save({score = 53}))
assert(app_data.load().score == 53)

-- Fail only the final rename, after the primary has moved to the backup.
local rename = os.rename
os.rename = function(from, to)
    if from == path .. ".tmp" then return nil, "commit failed" end
    return rename(from, to)
end
local saved, save_err = app_data.save({score = 61})
os.rename = rename
assert(not saved and save_err.code == "io_error" and storage.exists(path))
assert(app_data.load().score == 53)
assert(app_data.save({score = 61}))

-- A failed reload blocks writes to that file only.
assert(os.remove(path))
assert(os.remove(path .. ".bak"))
assert(storage.mkdir(path))
local result, reason = app_data.load()
assert(not result and reason.code == "io_error")
local ok, blocked = app_data.save({})
assert(not ok and blocked.code == "not_loaded")
assert(app_data.save(extra, "extra"))
