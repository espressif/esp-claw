-- Verify calibration, independent windows and resource-free data processing.
local audio = require("audio")
local ipc = require("thread").ipc
local before = audio.info()
local pcm <close> = assert(ipc.buffer(2048))
audio.pcm.tone(pcm, 2048, {sample_rate = 16000, channels = 1, freq_hz = 1000, gain = 0.5})
local a <close> = assert(audio.analyzer({sample_rate = 16000, fft_size = 1024, bands = 511, remove_dc = false}))
local b <close> = assert(audio.analyzer({sample_rate = 16000, fft_size = 256, bands = 127, remove_dc = false}))
local level <close> = assert(audio.analyzer({sample_rate = 16000, fft_size = 0, hop_size = 320}))
assert(a:last() == false and b:last() == false)
assert(a:push(pcm, 1024) == false)
local result = assert(a:push(pcm, 1024))
assert(#result.bands == 511)
assert(math.abs(result.rms - math.sqrt(0.125)) < 0.001)
assert(math.abs(result.peak - 0.5) < 0.001)
assert(math.abs(result.peak_freq_hz - 1000) < 16)
assert(math.abs(result.peak_band_db - 20 * math.log(0.5, 10)) < 0.1)
local small = assert(b:push(pcm, 2048))
assert(#small.bands == 127 and math.abs(small.peak_freq_hz - 1000) < 63)
local measured = assert(level:push(pcm, 2048))
assert(measured.bands == nil and math.abs(measured.rms - result.rms) < 0.001)
assert(a:reset() and a:last() == false)
assert(a:push(pcm, 0) == false)
assert(a:push(pcm, 2048).fft_size == 1024)
assert(a:close() and a:close())
assert(not pcall(function() a:push(pcm, 2048) end))
for _, opts in ipairs({
    {sample_rate = 16000, fft_size = 96},
    {sample_rate = 16000, smoothing = 1},
    {sample_rate = 16000, min_db = 0, max_db = 0},
    {sample_rate = 16000, min_hz = 1000, max_hz = 1001, bands = 2},
    {sample_rate = 16000, bands = 256},
    {sample_rate = 16000, hop_size = 513},
}) do
    assert(not pcall(function() audio.analyzer(opts) end))
end
assert(audio.info().inputs.free == before.inputs.free)
assert(audio.info().tracks.free == before.tracks.free)
return {analysis_complete = true}
