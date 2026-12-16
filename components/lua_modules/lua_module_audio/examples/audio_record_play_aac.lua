local audio = require("audio")
local ipc = require("thread").ipc
local storage = require("storage")

local path = storage.join_path(storage.get_root_dir(), "rec.aac")
local format = {sample_rate = 16000, channels = 1, bits = 16}
local input <close> = assert(audio.open_input(format))
local writer <close> = assert(audio.writer(path, {input = input:info()}))
local buf <close> = assert(ipc.buffer(640))
assert(input:clear())
local remaining = 16000 * 3 * 2
while remaining > 0 do
    local want = remaining < 640 and remaining or 640
    local got = assert(input:read_into(buf, want))
    if got > 0 then
        assert(writer:write(buf, got) == got)
        remaining = remaining - got
    end
end
local info = assert(writer:finish())
print(string.format("[audio_record_play_aac] path=%s bytes=%d duration=%.1fms padding=%d",
    info.path, info.bytes, info.duration_ms, info.padding_frames))
local player <close> = assert(audio.player({gain = 0.4}))
assert(player:play(path, {wait = true}))
assert(player:status().state == "finished")
