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

-- Exercise standalone audio.converter across bypass, resampling, channel/bit conversion, and small outputs.
assert(not pcall(function() return audio.converter({}) end))
assert(not pcall(function() return audio.converter({input = {sample_rate = 16000, bits = 24}}) end))
do
    local bypass <close> = assert(audio.converter({input = {sample_rate = 16000, channels = 1, bits = 16}}))
    local cinfo = assert(bypass:info())
    assert(cinfo.input.sample_rate == 16000 and cinfo.output.sample_rate == 16000 and cinfo.output.bits == 16)
    local out <close> = assert(ipc.buffer(640))
    local c1, p1 = assert(bypass:convert_into(original, out))
    assert(c1 == 640 and p1 == 640 and ipc.bytes(out, p1) == original)
    assert(bypass:finish() and bypass:status().state == "finished")
    assert(bypass:reset() and bypass:status().state == "open")
end
do
    local function convert(opts, data, slice, out_cap)
        local c <close> = assert(audio.converter(opts))
        local cinfo = assert(c:info())
        local out <close> = assert(ipc.buffer(out_cap))
        local chunks = {}
        local frame = cinfo.output.bytes_per_frame
        for at = 1, #data, slice do
            local sub = data:sub(at, at + slice - 1)
            local off = 1
            while off <= #sub do
                local consumed, produced = assert(c:convert_into(sub:sub(off), out))
                assert(consumed > 0 or produced > 0, "converter made no progress")
                assert(produced % frame == 0)
                if produced > 0 then chunks[#chunks + 1] = ipc.bytes(out, produced) end
                off = off + consumed
            end
        end
        assert(c:finish())
        for _ = 1, 10000 do
            local consumed, produced = assert(c:convert_into("", out))
            assert(consumed == 0)
            if produced > 0 then chunks[#chunks + 1] = ipc.bytes(out, produced) end
            if c:status().eof then break end
        end
        local st = c:status()
        assert(st.eof and st.state == "finished" and st.consumed_bytes == #data)
        assert(st.src_format == nil and st.format == nil)
        assert(cinfo.input.sample_rate == opts.input.sample_rate and cinfo.output.bits == opts.output.bits)
        assert(c:reset() and c:status().state == "open" and c:status().consumed_bytes == 0)
        return table.concat(chunks)
    end
    local opts = {
        input = {sample_rate = 16000, channels = 1, bits = 16},
        output = {sample_rate = 48000, channels = 2, bits = 32},
    }
    local long_src = original:rep(4)
    local small = convert(opts, long_src, 70, 24)
    local large = convert(opts, long_src, #long_src, 4096)
    assert(small == large)
    local out_frames = #small // 8
    local in_frames = #long_src // 2
    assert(out_frames >= in_frames * 3 - 1 and out_frames <= in_frames * 3 + 1)
end

local output <close> = assert(audio.open_output(fmt))
assert(output:info().sample_rate == 16000 and output:info().channels == 1 and output:info().opened == nil)
assert(audio.info().tracks.free == initial.tracks.free - 1)
assert(not pcall(function() output:write(pcm, 3, 0) end))
assert(not pcall(function() output:write(pcm, 2, 0, 1) end))
assert(not pcall(function() output:set_gain(0 / 0) end))
assert(not pcall(function() audio.open_output({bits = 24}) end))
local blocked = false
for _ = 1, 64 do
    local n = assert(output:write(pcm, 640, 0))
    assert(n >= 0 and n <= 640 and n % 2 == 0)
    if n == 0 then blocked = true; break end
end
assert(blocked, "output never applied backpressure")
assert(wait.any({output, output}, 2000)[output], "output space notification was lost")
local offset = 0
while offset < 640 do
    local n = assert(output:write(pcm, 640 - offset, 2000, offset))
    assert(n > 0 and n % 2 == 0)
    offset = offset + n
end
assert(output:drain())
assert(output:status().queued_bytes == 0 and output:status().in_flight_bytes == 0)
assert(output:clear())
assert(output:write(pcm, 640) == 640)
assert(output:drain())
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
assert(input:info().sample_rate == 16000 and input:info().buffer_ms >= 100 and input:info().opened == nil)
assert(input:clear())
assert(wait.any({input, input}, 2000)[input], "capture notification was lost")
local n = assert(input:read_into(pcm, 640, 2000))
assert(n > 0 and n % 2 == 0)
assert(input:set_gain(0))
assert(input:clear())
n = assert(input:read_into(pcm, 640, 2000))
assert(n > 0 and ipc.bytes(pcm, n) == string.rep("\0", n))
assert(input:status().available_bytes >= 0 and input:status().dropped_bytes >= 0)
assert(input:close() and input:close())
assert(wait.any({input}, 0)[input], "closed input is not terminal-ready")
assert(audio.info().inputs.free == initial.inputs.free)
return {pcm_endpoints_complete = true}
