-- Verify meter and spectrum calibration, DC suppression, independent windows and resource cleanup.
local audio = require("audio")
local ipc = require("thread").ipc
local before = audio.info()
assert(audio.analyzer == nil)

local pcm <close> = assert(ipc.buffer(2048))
audio.pcm.tone(pcm, 2048, {sample_rate = 16000, channels = 1, freq_hz = 1000, gain = 0.5})

local a <close> = assert(audio.spectrum({sample_rate = 16000, fft_size = 1024, bands = 511}))
local b <close> = assert(audio.spectrum({sample_rate = 16000, fft_size = 256, bands = 127}))
local meter <close> = assert(audio.meter({sample_rate = 16000, window_size = 320, hop_size = 160}))
local default_meter <close> = assert(audio.meter({sample_rate = 16000}))

local info = assert(a:info())
assert(info.sample_rate == 16000 and info.channels == 1 and info.bits == 16 and info.bytes_per_frame == 2)
assert(info.fft_size == 1024 and info.hop_size == 1024 and info.bands == 511)
assert(#info.band_edges_hz == 512)
assert(math.abs(info.band_edges_hz[1] - 16000 / 1024) < 1e-4)
assert(math.abs(info.band_edges_hz[512] - 8000) < 1e-4)
for i = 2, #info.band_edges_hz do
    assert(info.band_edges_hz[i] > info.band_edges_hz[i - 1])
end

local minfo = assert(meter:info())
assert(minfo.sample_rate == 16000 and minfo.window_size == 320 and minfo.hop_size == 160 and minfo.fft_size == nil)
local dinfo = assert(default_meter:info())
assert(dinfo.window_size == 320 and dinfo.hop_size == 320)

assert(a:last() == false and b:last() == false and meter:last() == false)
assert(a:push(pcm, 1024) == false)
local result = assert(a:push(pcm, 1024))
assert(#result.bands == 511)
assert(result.rms == nil and result.peak == nil and result.band_db == nil and result.fft_size == nil and result.sample_rate == nil)
assert(math.abs(result.peak_freq_hz - 1000) < 16)
assert(math.abs(result.peak_db - 20 * math.log(0.5, 10)) < 0.1)

local target_band, max_db, max_band = nil, -math.huge, nil
for i = 1, 511 do
    if info.band_edges_hz[i] <= 1000 and 1000 < info.band_edges_hz[i + 1] then
        target_band = i
    end
    if result.bands[i] > max_db then
        max_db = result.bands[i]
        max_band = i
    end
end
assert(target_band and max_band == target_band)
assert(math.abs(max_db - result.peak_db) < 1e-4)
assert(math.abs(result.bands[target_band] - 20 * math.log(0.5, 10)) < 0.1)

local last = assert(a:last())
assert(#last.bands == 511 and math.abs(last.bands[max_band] - result.bands[max_band]) < 1e-4)
local small = assert(b:push(pcm, 2048))
assert(#small.bands == 127 and math.abs(small.peak_freq_hz - 1000) < 63)

-- Sliding meter yields at 160-frame hop once its 320-frame window fills.
assert(meter:push(pcm, 320) == false)
local measured = assert(meter:push(pcm, 320))
assert(measured.bands == nil and measured.rms_db <= 0 and measured.peak_db <= 0)
assert(math.abs(measured.rms - math.sqrt(0.125)) < 0.001)
assert(math.abs(measured.peak - 0.5) < 0.001)
assert(math.abs(measured.rms_db - 20 * math.log(math.sqrt(0.125), 10)) < 0.05)
assert(math.abs(measured.peak_db - 20 * math.log(0.5, 10)) < 0.05)
assert(meter:push(pcm, 320).rms > 0)
local mlast = assert(meter:last())
assert(math.abs(mlast.rms - measured.rms) < 0.001)

-- Verify DC offset is included in time-domain meter RMS but suppressed in spectrum.
local dc_chunks = {}
for i = 0, 1023 do
    local sample = 0.25 + 0.25 * math.sin(2 * math.pi * 1000 * i / 16000)
    dc_chunks[i + 1] = string.pack("<i2", math.floor(sample * 32767 + 0.5))
end
local dc_pcm = table.concat(dc_chunks)
assert(a:reset() and a:last() == false)
local dc_spec = assert(a:push(dc_pcm))
assert(math.abs(dc_spec.peak_freq_hz - 1000) < 16)
assert(math.abs(dc_spec.peak_db - 20 * math.log(0.25, 10)) < 0.1)
assert(dc_spec.bands[1] < -40)
assert(meter:reset() and meter:last() == false)
local dc_level = assert(meter:push(dc_pcm))
assert(math.abs(dc_level.rms - math.sqrt(0.25 * 0.25 + 0.25 * 0.25 / 2)) < 0.002)

assert(a:reset() and a:last() == false)
assert(a:push(pcm, 0) == false)
assert(#a:push(pcm, 2048).bands == 511)
assert(a:close() and a:close())
assert(not pcall(function() a:info() end))
assert(not pcall(function() a:push(pcm, 2048) end))
assert(meter:close() and meter:close())
assert(not pcall(function() meter:info() end))
assert(not pcall(function() meter:push(pcm, 640) end))

for _, opts in ipairs({
    {sample_rate = 16000, fft_size = 0},
    {sample_rate = 16000, fft_size = 96},
    {sample_rate = 16000, min_hz = 1000, max_hz = 1001, bands = 2},
    {sample_rate = 16000, bands = 256},
    {sample_rate = 16000, hop_size = 513},
}) do
    assert(not pcall(function() audio.spectrum(opts) end))
end
for _, opts in ipairs({
    {sample_rate = 16000, window_size = 0},
    {sample_rate = 16000, window_size = 320, hop_size = 321},
}) do
    assert(not pcall(function() audio.meter(opts) end))
end

assert(audio.info().inputs.free == before.inputs.free)
assert(audio.info().tracks.free == before.tracks.free)
return {analysis_complete = true}
