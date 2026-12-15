-- Exercise composable PCM endpoints without relying on a particular board format.
local audio = require("audio")
local ipc = require("thread").ipc
local wait = require("wait")
local initial = audio.info()
assert(initial.capabilities.input and initial.capabilities.output and initial.capabilities.pcm)
local fmt = {sample_rate = 16000, channels = 1, bits = 16}
local pcm <close> = assert(ipc.buffer(640))
local phase = audio.pcm.tone(pcm, 640, {sample_rate = 16000, channels = 1, freq_hz = 1000, gain = 0.5})
assert(phase >= 0 and phase < 1)
do
    local cycles <close> = assert(ipc.buffer(3200))
    local next_phase = 0
    for _ = 1, 3 do
        next_phase = audio.pcm.tone(cycles, 3200, {sample_rate=16000,freq_hz=440,gain=0,phase=next_phase})
        assert(next_phase >= 0 and next_phase < 1, "tone phase rounded outside its public range")
    end
end
local original = ipc.bytes(pcm, 640)
local rms, peak = 0.0, 0
for sample in original:gmatch("..") do
    local value = string.unpack("<i2", sample)
    rms = rms + value * value
    peak = math.max(peak, math.abs(value))
end
assert(peak > 16000 and peak < 16400)
assert(math.abs(math.sqrt(rms / 320) / 32768 - math.sqrt(0.125)) < 0.001)
assert(audio.pcm.gain(pcm, 640, 0.5))
local quiet = ipc.bytes(pcm, 640)
for at = 1, #quiet, 2 do
    assert(math.abs(string.unpack("<i2", quiet, at) - string.unpack("<i2", original, at) * 0.5) <= 1)
end
assert(audio.pcm.mix(pcm, original, 640, 0.5))
local mixed = ipc.bytes(pcm, 640)
for at = 1, #original, 2 do
    assert(math.abs(string.unpack("<i2", mixed, at) - string.unpack("<i2", original, at)) <= 1)
end

local output <close> = assert(audio.open_output(fmt))
assert(output:info().sample_rate == 16000 and output:info().channels == 1)
assert(audio.info().tracks.free == initial.tracks.free - 1)
assert(not pcall(function() output:write_from(pcm, 3, 0) end))
assert(not pcall(function() output:write_from(pcm, 2, 0, 1) end))
assert(not pcall(function() output:set_gain(0 / 0) end))
assert(not pcall(function() audio.open_output({bits = 24}) end))
local blocked = false
for _ = 1, 64 do
    local n = assert(output:write_from(pcm, 640, 0))
    assert(n >= 0 and n <= 640 and n % 2 == 0)
    if n == 0 then blocked = true; break end
end
assert(blocked, "output never applied backpressure")
assert(wait.any({output, output}, 2000)[output], "output space notification was lost")
local offset = 0
while offset < 640 do
    local n = assert(output:write_from(pcm, 640 - offset, 2000, offset))
    assert(n > 0 and n % 2 == 0)
    offset = offset + n
end
assert(output:flush())
assert(output:status().queued_bytes == 0 and output:status().in_flight_bytes == 0)
assert(output:stop())
assert(output:write_from(pcm, 640) == 640)
assert(output:flush())
assert(output:close() and output:close())
assert(wait.any({output}, 0)[output], "closed output is not terminal-ready")
assert(audio.info().tracks.free == initial.tracks.free)

local outputs = {}
for i = 1, initial.tracks.total do outputs[i] = assert(audio.open_output(fmt)) end
local extra, err = audio.open_output(fmt)
assert(extra == nil and err.code == "busy")
for _, item in ipairs(outputs) do assert(item:close()) end
assert(audio.info().tracks.free == initial.tracks.free)

local input <close> = assert(audio.open_input({sample_rate = 16000, channels = 1, buffer_ms = 100}))
assert(input:info().sample_rate == 16000 and input:info().buffer_ms >= 100)
assert(input:flush())
assert(wait.any({input, input}, 2000)[input], "capture notification was lost")
local n = assert(input:read_into(pcm, 640, 2000))
assert(n > 0 and n % 2 == 0)
assert(input:set_gain(0))
assert(input:flush())
n = assert(input:read_into(pcm, 640, 2000))
assert(n > 0 and ipc.bytes(pcm, n) == string.rep("\0", n))
assert(input:status().available_bytes >= 0 and input:status().dropped_bytes >= 0)
assert(input:close() and input:close())
assert(wait.any({input}, 0)[input], "closed input is not terminal-ready")
assert(audio.info().inputs.free == initial.inputs.free)
return {pcm_endpoints_complete = true}
