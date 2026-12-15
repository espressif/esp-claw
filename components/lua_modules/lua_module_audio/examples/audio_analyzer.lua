local audio = require("audio")
local ipc = require("thread").ipc

local format = {sample_rate = 16000, channels = 1, bits = 16}
local input <close> = assert(audio.open_input(format))
local analyzer <close> = assert(audio.analyzer(format))
local pcm <close> = assert(ipc.buffer(1024))
local result
repeat
    local bytes = assert(input:read_into(pcm))
    local res, err = analyzer:push(pcm, bytes)
    if res == nil then
        error(err and err.message or tostring(err))
    end
    result = res
until result
print(string.format("[audio_analyzer] rms=%.3f peak=%.3f peak_freq=%.1fHz peak_db=%.1f bands=%d",
    result.rms, result.peak, result.peak_freq_hz, result.peak_band_db, #result.bands))
