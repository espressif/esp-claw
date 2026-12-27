local storage = require("storage")

local data = storage.get_root_dir()
assert(storage.join_path(data, "", "a//", "/b") == data .. "/a/b")
assert(storage.format_data == nil, "format_data requires an application integration")

local dir = storage.join_path(data, "storage_api", "nested")
assert(storage.mkdir(dir) and storage.mkdir(dir))
local path = storage.join_path(dir, "file.txt")
do
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write("hello") and file:close())
end
assert(storage.exists(path))
local info = assert(storage.stat(path))
assert(info.type == "file" and info.size == 5)
assert(assert(storage.stat(dir)).type == "dir")
do
    local r, err = storage.stat(storage.join_path(dir, "missing"))
    assert(r == nil and tostring(err):find("^ENOENT: storage%.stat failed"))
end
local mk, mk_err = storage.mkdir(path)
assert(mk == nil and mk_err.code == "ENOTDIR", "mkdir must fail on an existing file")

local entries = assert(storage.listdir(dir))
assert(#entries == 1 and entries[1].name == "file.txt" and entries[1].type == "file")
local miss, miss_err = storage.listdir(storage.join_path(dir, "missing"))
assert(miss == nil and miss_err.code == "ENOENT")
local notdir, notdir_err = storage.listdir(path)
assert(notdir == nil and notdir_err.code == "ENOTDIR")

-- The test app installs a fixed space provider; tostring() accepts both integer and decimal-string forms.
local space = storage.get_free_space()
assert(tostring(space.total) == "8589934592" and tostring(space.free) == "2147483648")
assert(tostring(space.used) == "6442450944")

assert(storage.remove_tree(storage.join_path(data, "storage_api")))
assert(not storage.exists(dir))
return true
