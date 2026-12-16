-- Codec framing, padding and packet boundaries must be independent of application slicing.
local audio = require("audio")
local ipc = require("thread").ipc
local test = require("audio_test")
local before = test.stats()
local resources = audio.info()
local encoder_formats = {}
for _, fmt in ipairs(resources.capabilities.encoder_formats) do
    encoder_formats[fmt] = true
end
local function rejected(fn)
    local ok, value = pcall(fn)
    assert(not ok or value == nil)
end
for _, opts in ipairs({
    {format = "wav", input = {sample_rate = 16000}},
    {format = "aac"},
    {format = "aac", input = {sample_rate = 16000, bits = 32}},
    {format = "aac", input = {sample_rate = 16000}, output = {sample_rate = 16000, bits = 32}},
    {format = "aac", input = {sample_rate = 16000}, frame_ms = 20},
    {format = "opus", input = {sample_rate = 16000}, frame_ms = 30},
    {format = "opus", input = {sample_rate = 44100}},
    {format = "opus", input = {sample_rate = 16000}, application = "invalid"},
    {format = "opus", input = {sample_rate = 16000}, complexity = 11},
    {format = "opus", input = {sample_rate = 16000}, application = "audio", dtx = true},
    {format = "opus", input = {sample_rate = 48000}, application = "voip", dtx = true},
    {format = "aac", input = {sample_rate = 16000}, application = "voip"},
    {format = "aac", input = {sample_rate = 16000}, complexity = 2},
    {format = "aac", input = {sample_rate = 16000}, vbr = true},
    {format = "aac", input = {sample_rate = 16000}, fec = true},
    {format = "aac", input = {sample_rate = 16000}, dtx = true},
    {format = "aac", input = {sample_rate = 16000}, path = "unused.aac"},
}) do rejected(function() return audio.encoder(opts) end) end

local function produce(config, pcm, chunk_frames)
    local e <close> = assert(audio.encoder(config))
    local cfg = assert(e:info())
    assert(cfg.format == config.format and cfg.input.sample_rate == config.input.sample_rate)
    local frame_bytes = cfg.input.bytes_per_frame
    local packets = {}
    local function append(result)
        for _, packet in ipairs(assert(result)) do
            assert(type(packet) == "string" and #packet > 0)
            packets[#packets + 1] = packet
        end
    end
    assert(#e:encode("") == 0)
    for at = 1, #pcm, frame_bytes * chunk_frames do append(e:encode(pcm:sub(at, at + frame_bytes * chunk_frames - 1))) end
    append(e:finish())
    local status = e:status()
    for _, key in ipairs({"input_frames", "padding_frames", "bytes", "packets"}) do assert(math.type(status[key]) == "integer") end
    assert(status.state == "finished" and status.input_frames == #pcm / frame_bytes)
    assert(status.bytes == #table.concat(packets) and status.packets == #packets)
    assert(#e:finish() == 0 and e:status().bytes == status.bytes)
    local value, err = e:encode("")
    assert(value == nil and err.code == "invalid_state")
    assert(e:reset())
    local fresh = e:status()
    assert(fresh.state == "open" and fresh.input_frames == 0 and fresh.padding_frames == 0)
    assert(#e:finish() == 0 and e:status().packets == 0)
    assert(e:close() and e:close())
    rejected(function() return e:status() end)
    rejected(function() return e:info() end)
    return packets, status
end
if args and args.matrix then
    local kind = args.matrix
    if not encoder_formats[kind] then
        return {encoding_matrix_complete = true, skipped = true}
    end
    local rates = kind == "opus" and {8000, 12000, 16000, 24000, 48000} or {8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000}
    local durations = kind == "opus" and {10, 20, 40, 60} or {0}
    for _, rate in ipairs(rates) do
        for channels = 1, 2 do
            for _, duration in ipairs(durations) do
                local frame = kind == "opus" and rate * duration // 1000 or 1024
                local config = {format = kind, input = {sample_rate = rate, channels = channels}}
                if kind == "opus" then config.frame_ms = duration end
                local bytes = (frame + 1) * channels * 2
                local buf <close> = assert(ipc.buffer(bytes))
                audio.pcm.tone(buf, bytes, {sample_rate = rate, channels = channels, freq_hz = 1000})
                local packets, status = produce(config, ipc.bytes(buf, bytes), 4096)
                assert(#packets == 2 and status.padding_frames == frame - 1)
            end
        end
    end
    assert(test.stats().tasks == before.tasks)
    return {encoding_matrix_complete = true, minimum_stack_bytes = test.stats().job_stack_min_bytes}
end

for _, kind in ipairs({"aac", "opus"}) do
    if encoder_formats[kind] then
    local frames = kind == "aac" and 1601 or 641
    local buf <close> = assert(ipc.buffer(frames * 2))
    audio.pcm.tone(buf, frames * 2, {sample_rate = 16000, freq_hz = 1000, gain = 0.3})
    local pcm = ipc.bytes(buf, frames * 2)
    local config = {format = kind, input = {sample_rate = 16000, channels = 1}}
    local a, status = produce(config, pcm, 1)
    local b = produce(config, pcm, 640)
    assert(#a == #b and table.concat(a) == table.concat(b), "codec packets changed with input slicing: " .. kind)
    local codec_frame = kind == "aac" and 1024 or 320
    assert(#a == math.ceil(frames / codec_frame))
    assert(status.padding_frames == #a * codec_frame - frames)
    assert(math.abs(status.duration_ms - frames * 1000 / 16000) < 0.001)
    if kind == "aac" then
        for _, packet in ipairs(a) do
            local b1, b2, _, b4, b5, b6 = packet:byte(1, 6)
            assert(b1 == 255 and b2 & 240 == 240, "AAC packet is missing ADTS")
            local bytes = ((b4 & 3) << 11) | (b5 << 3) | (b6 >> 5)
            assert(bytes == #packet, "AAC packet did not preserve a complete frame")
        end
    end
    if kind == "opus" then
        for _, tuned in ipairs({
            {format = "opus", input = {sample_rate = 16000, channels = 1}, application = "audio", complexity = 5, vbr = true, fec = true},
            {format = "opus", input = {sample_rate = 16000, channels = 1}, application = "voip", complexity = 2, vbr = true, dtx = true},
            {format = "opus", input = {sample_rate = 16000, channels = 1}, application = "lowdelay", complexity = 0},
        }) do
            local tp = produce(tuned, pcm, 320)
            assert(#tp == #a)
        end
    end
    end
end
-- Fixed resampler blocks and explicit finish preserve source-grid rounding.
do
    local frames = 9454
    local buf <close> = assert(ipc.buffer(frames * 2))
    audio.pcm.tone(buf, frames * 2, {sample_rate = 44100, freq_hz = 1000})
    local pcm = ipc.bytes(buf, frames * 2)
    local config = {
        format = "aac",
        input = {sample_rate = 44100, channels = 1},
        output = {sample_rate = 48000, channels = 2},
    }
    local a, status = produce(config, pcm, 137)
    local b = produce(config, pcm, 4096)
    assert(table.concat(a) == table.concat(b))
    local converted = #a * 1024 - status.padding_frames
    assert(converted >= math.floor(frames * 48000 / 44100) and converted <= math.ceil(frames * 48000 / 44100))
end
assert(audio.info().tracks.free == resources.tracks.free and audio.info().inputs.free == resources.inputs.free)
assert(audio.info().decoders.free == resources.decoders.free)
assert(test.stats().tasks == before.tasks)
return {encoding_complete = true}
