-- Save text under DATA so a reader never sees a half-written file, then list the folder.
-- args: dir (relative to the DATA root, default "notes"), name (default "note.txt"), text (default "hello").
local storage = require("storage")

local a = type(args) == "table" and args or {}
local dir = storage.join_path(storage.get_root_dir(), a.dir or "notes")
local path = storage.join_path(dir, a.name or "note.txt")
local text = a.text or "hello"

-- Byte counts beyond the Lua integer range are decimal strings; tonumber handles both forms.
local space = storage.get_free_space()
assert(tonumber(space.free) > #text, "not enough free space in DATA")

storage.mkdir(dir)
-- Write a temporary copy first. FAT rename does not replace an existing file, so remove the old one just before the swap.
local tmp = path .. ".tmp"
do
    local file <close> = assert(io.open(tmp, "wb"))
    assert(file:write(text))
end
if storage.exists(path) then
    assert(os.remove(path))
end
assert(os.rename(tmp, path))

local entries = {}
for _, entry in ipairs(storage.listdir(dir)) do
    entries[#entries + 1] = entry.name
end
local info = assert(storage.stat(path))
return {path = path, size = info.size, entries = entries}
