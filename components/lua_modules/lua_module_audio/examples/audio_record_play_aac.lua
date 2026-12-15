local utils = require("audio").utils
local storage = require("storage")

local path = storage.join_path(storage.get_root_dir(), "rec.aac")
local info = assert(utils.record(path, 3000))
print(string.format("[audio_record_play_aac] path=%s bytes=%d duration=%.1fms padding=%d",
    info.path, info.bytes, info.duration_ms, info.padding_frames))
local player <close> = assert(utils.player({gain = 0.4}))
assert(player:play(path, {wait = true}))
assert(player:status().state == "finished")
