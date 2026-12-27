local audio = require("audio")
local ipc = require("thread").ipc

local format = {sample_rate = 16000, channels = 1, bits = 16}
local input <close> = assert(audio.open_input(format))
local meter <close> = assert(audio.meter(format))
local spectrum <close> = assert(audio.spectrum(format))
local pcm <close> = assert(ipc.buffer(1024))
local level, spec
repeat
    local bytes = assert(input:read_into(pcm))
    local m, merr = meter:push(pcm, bytes)
    if m == nil then
        error(merr and merr.message or tostring(merr))
    end
    local s, serr = spectrum:push(pcm, bytes)
    if s == nil then
        error(serr and serr.message or tostring(serr))
    end
    level = m or level
    spec = s or spec
until level and spec
print(string.format("[audio_spectrum] rms=%.1fdB peak=%.1fdB peak_freq=%.1fHz spec_peak=%.1fdB bands=%d",
    level.rms_db, level.peak_db, spec.peak_freq_hz, spec.peak_db, #spec.bands))
