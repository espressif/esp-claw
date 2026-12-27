-- Exercise media reader EOF, read_all, backpressure teardown and independent output ownership.
local audio = require("audio")
local storage = require("storage")
local ipc = require("thread").ipc
local wait = require("wait")
local time = require("time")
local path = storage.join_path(storage.get_root_dir(), "decode.wav")
local pcm = string.pack("<i2i2i2i2", 100, -200, 300, -400):rep(2363) .. "\1\0\2\0"
local header = string.pack("<c4I4c4c4I4I2I2I4I4I2I2c4I4", "RIFF", 36 + #pcm, "WAVE", "fmt ", 16, 1, 1, 16000, 32000, 2, 16, "data", #pcm)
do
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write(header, pcm))
end
local initial = audio.info()
local opts = {sample_rate = 16000, channels = 1, bits = 16, buffer_bytes = 64}
local buf <close> = assert(ipc.buffer(638))
local reader <close> = assert(audio.reader(path, opts))
local rinfo = assert(reader:info())
assert(rinfo.sample_rate == 16000 and rinfo.channels == 1 and rinfo.bits == 16 and rinfo.buffer_bytes == 64)
assert(reader:status().format == nil)
assert(audio.info().tracks.free == initial.tracks.free)
assert(audio.info().decoders.free == initial.decoders.free - 1)
local total = 0
while true do
    assert(wait.any({reader}, 5000)[reader], "reader did not wake")
    local n, eof = reader:read_into(buf, 638, 5000)
    assert(n, tostring(eof))
    assert(n % 2 == 0)
    assert(ipc.bytes(buf, n) == pcm:sub(total + 1, total + n), "decoded PCM changed")
    total = total + n
    if eof then break end
end
assert(total == #pcm, "EOF lost the final PCM frames")
local n, eof = reader:read_into(buf, 638, 0)
assert(n == 0 and eof and reader:status().eof)
assert(reader:close() and reader:close())
assert(wait.any({reader}, 0)[reader])
assert(audio.info().decoders.free == initial.decoders.free)
do
    local seeker <close> = assert(audio.reader(path, opts))
    assert(wait.any({seeker}, 5000)[seeker])
    local head_n = assert(seeker:read_into(buf, 638, 5000))
    assert(head_n > 0)
    assert(not pcall(function() seeker:seek(-1) end))
    assert(seeker:seek(250))
    local tail = {}
    while true do
        assert(wait.any({seeker}, 5000)[seeker], "seeker did not wake")
        local sn, seof = seeker:read_into(buf, 638, 5000)
        assert(sn, tostring(seof))
        if sn > 0 then
            tail[#tail + 1] = ipc.bytes(buf, sn)
        end
        if seof then break end
    end
    local joined = table.concat(tail)
    assert(#joined > 0 and #joined < #pcm and joined == pcm:sub(#pcm - #joined + 1), "seeked PCM mismatch")
    assert(seeker:seek(0))
    local replay_total = 0
    while true do
        assert(wait.any({seeker}, 5000)[seeker])
        local rn, reof = seeker:read_into(buf, 638, 5000)
        assert(rn, tostring(reof))
        if rn > 0 then
            assert(ipc.bytes(buf, rn) == pcm:sub(replay_total + 1, replay_total + rn), "seek(0) PCM changed")
            replay_total = replay_total + rn
        end
        if reof then break end
    end
    assert(replay_total == #pcm, "seek(0) lost final frames")
end
do
    local at_start <close> = assert(audio.reader(path, {sample_rate = 16000, channels = 1, bits = 16, buffer_bytes = 64, start_ms = 250}))
    local tail = {}
    while true do
        assert(wait.any({at_start}, 5000)[at_start], "start_ms reader did not wake")
        local sn, seof = at_start:read_into(buf, 638, 5000)
        assert(sn, tostring(seof))
        if sn > 0 then tail[#tail + 1] = ipc.bytes(buf, sn) end
        if seof then break end
    end
    local joined = table.concat(tail)
    assert(#joined > 0 and #joined < #pcm and joined == pcm:sub(#pcm - #joined + 1), "start_ms PCM mismatch")
end
assert(audio.info().decoders.free == initial.decoders.free)
-- Closing a full source must release the producer before freeing its buffer.
for _ = 1, 3 do
    local full <close> = assert(audio.reader("file://" .. path, opts))
    assert(wait.any({full}, 5000)[full])
    time.sleep_ms(50)
    assert(full:close())
    assert(audio.info().decoders.free == initial.decoders.free)
end
assert(not pcall(function() audio.reader("file://host/elsewhere.wav", opts) end))
assert(not pcall(function() audio.reader(path .. "\0hidden", opts) end))
assert(not pcall(function() audio.reader("ftp://host/a.wav", opts) end))
do
    local r1 <close> = assert(audio.reader(path, opts))
    local decoded <close>, bytes = r1:read_all(#pcm)
    assert(decoded and bytes == #pcm and ipc.bytes(decoded, bytes) == pcm)
end
do
    local r2 <close> = assert(audio.reader(path, opts))
    local truncated, err = r2:read_all(#pcm - 1)
    assert(truncated == nil and err.code == "no_memory", "read_all silently truncated the source")
end
assert(audio.info().decoders.free == initial.decoders.free)
assert(os.remove(path))
return {decoder_complete = true}
