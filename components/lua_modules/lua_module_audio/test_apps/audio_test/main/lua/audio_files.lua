-- Files become complete only after explicit finish; input slicing must not alter framing.
local audio = require("audio")
local ipc, storage = require("thread").ipc, require("storage")
local root = storage.get_root_dir()
local function path(name) return storage.join_path(root, name) end
local function rejected(fn)
    local ok, value = pcall(fn)
    assert(not ok or value == nil)
end
local function contents(file_path)
    local file <close> = assert(io.open(file_path, "rb"))
    return assert(file:read("*a"))
end
local pcm <close> = assert(ipc.buffer(3202))
audio.pcm.tone(pcm, 3202, {sample_rate = 16000, freq_hz = 1000, gain = 0.3})
local source = ipc.bytes(pcm, 3202)
for _, case in ipairs({
    {path("x.wav"), "invalid"},
    {path("x.wav"), {}},
    {path("x.wav"), {input = {sample_rate = 16000, bits = 32}}},
    {path("x.opus"), {input = {sample_rate = 16000}, format = "opus"}},
    {"/outside.wav", {input = {sample_rate = 16000}}},
}) do
    rejected(function() return audio.writer(case[1], case[2]) end)
end
for _, kind in ipairs({"wav", "aac"}) do
    local file_path = path("encoded." .. kind)
    local e <close> = assert(audio.writer("file://" .. file_path, {input = {sample_rate = 16000}}))
    rejected(function() return e:write("x") end)
    rejected(function() return e:write(string.rep("\0", 32768)) end)
    assert(e:info().path == file_path and e:info().format == kind and e:info().input.sample_rate == 16000)
    assert(e:status().input_frames == 0)
    for at = 1, #source, 274 do assert(e:write(source:sub(at, at + 273)) == math.min(274, #source - at + 1)) end
    local info = assert(e:finish())
    assert(info.state == "finished" and info.format == kind and info.input_frames == 1601)
    assert(info.path == file_path and math.abs(info.duration_ms - 100.0625) < 0.001)
    assert(e:finish().bytes == info.bytes and e:status().bytes == info.bytes)
    local invalid, err = e:write("")
    assert(invalid == nil and err.code == "invalid_state")
    assert(e:close() and e:close())
    local data = contents(file_path)
    assert(#data == info.bytes)
    if kind == "wav" then
        assert(data:sub(1, 4) == "RIFF" and data:sub(9, 12) == "WAVE")
        assert(string.unpack("<I4", data, 5) == #data - 8)
        assert(string.unpack("<I4", data, 41) == #source)
        assert(data:sub(45) == source and info.padding_frames == 0 and info.packets == 0)
    else
        assert(info.packets == 2 and info.padding_frames == 447)
        assert(data:byte(1) == 255)
    end
    local r <close> = assert(audio.reader(file_path, {sample_rate = 16000, channels = 1, bits = 16}))
    local decoded <close>, bytes = r:read_all()
    assert(decoded and bytes == (kind == "wav" and #source or 4096))
    if kind == "wav" then assert(ipc.bytes(decoded, bytes) == source) end
    assert(r:close() and os.remove(file_path))
end
-- A failed codec constructor cannot truncate an existing file.
do
    local file <close> = assert(io.open(path("preserve.aac"), "wb"))
    assert(file:write("preserved"))
end
rejected(function() return audio.writer(path("preserve.aac"), {input = {sample_rate = 192000}}) end)
assert(contents(path("preserve.aac")) == "preserved")
assert(os.remove(path("preserve.aac")))
-- Closing without finish discards pending codec frames instead of appending a phantom packet.
do
    local file_path = path("unfinished.aac")
    local e <close> = assert(audio.writer(file_path, {input = {sample_rate = 16000}}))
    assert(e:write("\1\0") == 2 and e:close())
    assert(#contents(file_path) == 0)
    assert(os.remove(file_path))
end
return {files_complete = true}
