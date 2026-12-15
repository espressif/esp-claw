-- Encoded slicing and small PCM destinations must preserve every complete frame.
local audio, ipc = require("audio"), require("thread").ipc
local test = require("audio_test")
local before, resources = test.stats(), audio.info()
local encoder_formats, decoder_formats = {}, {}
for _, fmt in ipairs(resources.capabilities.stream_encoder_formats) do encoder_formats[fmt] = true end
for _, fmt in ipairs(resources.capabilities.stream_decoder_formats) do decoder_formats[fmt] = true end
local function check_resources()
    local after = audio.info()
    assert(after.tracks.free == resources.tracks.free and after.inputs.free == resources.inputs.free)
    assert(after.decoders.free == resources.decoders.free and test.stats().tasks == before.tasks)
end
local function rejected(fn)
    local ok, result = pcall(fn)
    assert(not ok or result == nil)
end
local function decode(options, packets, slice, capacity)
    local d <close> = assert(audio.stream_decoder(options))
    local buffer <close> = assert(ipc.buffer(capacity))
    local chunks, consumed_total, produced_total = {}, 0, 0
    local function feed(data)
        local at = 1
        while at <= #data do
            local consumed, produced = d:decode_into(data:sub(at), buffer)
            assert(consumed, type(produced) == "table" and produced.message or "decode failed")
            assert(consumed >= 0 and consumed <= #data - at + 1 and produced >= 0 and produced <= capacity)
            if options.format == "opus" then assert(consumed == 0 or consumed == #data - at + 1) end
            assert(consumed > 0 or produced > 0, "decoder made no progress")
            assert(produced % ((options.channels or 1) * ((options.bits or 16) / 8)) == 0)
            if produced > 0 then chunks[#chunks + 1] = ipc.bytes(buffer, produced) end
            at = at + consumed
            consumed_total, produced_total = consumed_total + consumed, produced_total + produced
        end
    end
    for _, packet in ipairs(packets) do
        for at = 1, #packet, slice do feed(packet:sub(at, at + slice - 1)) end
    end
    assert(d:finish() and d:finish())
    for _ = 1, 100000 do
        local consumed, produced = d:decode_into("", buffer)
        assert(consumed == 0, type(produced) == "table" and produced.message or "drain failed")
        if produced > 0 then chunks[#chunks + 1] = ipc.bytes(buffer, produced) end
        produced_total = produced_total + produced
        if d:status().eof then break end
    end
    local status = d:status()
    assert(status.eof and status.state == "finished" and status.pending_encoded_bytes == 0)
    assert(status.pending_source_bytes == 0 and status.pending_bytes == 0)
    assert(status.consumed_bytes == consumed_total and status.produced_bytes == produced_total)
    rejected(function() return d:decode_into("x", buffer) end)
    assert(d:reset() and d:status().state == "open" and d:status().consumed_bytes == 0)
    assert(d:finish())
    assert(d:decode_into("", buffer) == 0 and d:status().eof)
    assert(d:close() and d:close())
    return table.concat(chunks)
end

if args and args.matrix then
    local kind = args.matrix
    if not (encoder_formats[kind] and decoder_formats[kind]) then
        return {stream_decode_matrix_complete=true, skipped=true}
    end
    local rates = kind == "opus" and {8000,12000,16000,24000,48000} or {8000,11025,12000,16000,22050,24000,32000,44100,48000,64000,88200,96000}
    local durations = kind == "opus" and {10,20,40,60} or {0}
    for _, rate in ipairs(rates) do
        for channels = 1, 2 do
            for _, duration in ipairs(durations) do
                local frame = kind == "opus" and rate * duration // 1000 or 1024
                local buffer <close> = assert(ipc.buffer((frame + 1) * channels * 2))
                audio.pcm.tone(buffer, nil, {sample_rate=rate,channels=channels,freq_hz=1000,gain=0.3})
                local config = {format=kind,sample_rate=rate,channels=channels}
                if kind == "opus" then config.frame_ms = duration end
                local encoder <close> = assert(audio.stream_encoder(config))
                local packets = assert(encoder:encode(buffer))
                for _, packet in ipairs(assert(encoder:finish())) do packets[#packets + 1] = packet end
                local options = {format=kind,src_sample_rate=rate,src_channels=channels,sample_rate=16000,channels=1}
                local pcm = decode(options, packets, kind == "opus" and 8192 or 7, 4096)
                local expected = #packets * frame * 16000 / rate
                assert(#pcm / 2 >= math.floor(expected) and #pcm / 2 <= math.ceil(expected), "decoded frame count changed")
            end
        end
    end
    if kind == "opus" then
        -- A CBR code-3 packet joins six 20 ms silence frames into the 120 ms boundary.
        for channels = 1, 2 do
            local packet = string.char(channels == 1 and 0xfb or 0xff, 6) .. string.rep("\xff\xfe", 6)
            for _, rate in ipairs({16000,48000}) do
                local options = {format="opus",src_sample_rate=48000,src_channels=channels,sample_rate=rate,channels=channels}
                local small = decode(options, {packet}, #packet, 60)
                assert(small == decode(options, {packet}, #packet, 4096))
                assert(#small == rate * 120 // 1000 * channels * 2, "120 ms packet lost PCM")
            end
        end
    end
    check_resources()
    return {stream_decode_matrix_complete=true}
end

for _, opts in ipairs({{}, {format="wav"}, {format="opus"}, {format="pcm",src_sample_rate=16000},
    {format="g711a",src_sample_rate=16000,src_channels=1}, {format="aac",path="ignored.aac"}}) do
    rejected(function() return audio.stream_decoder(opts) end)
end
local pcm_buffer <close> = assert(ipc.buffer(3202))
audio.pcm.tone(pcm_buffer, 3202, {sample_rate=16000, freq_hz=1000, gain=0.3})
local pcm = ipc.bytes(pcm_buffer, 3202)
local raw = {format="pcm",src_sample_rate=16000,src_channels=1,sample_rate=16000,channels=1}
assert(decode(raw, {pcm}, 1, 3) == pcm)
local converted = {format="pcm",src_sample_rate=16000,src_channels=1,sample_rate=48000,channels=2,bits=32}
assert(decode(converted, {pcm}, 17, 24) == decode(converted, {pcm}, #pcm, 4096))
for _, rate in ipairs({8000,11025,192000}) do
    local frames = math.min(9454, 4096 * rate // 192000)
    local source <close> = assert(ipc.buffer(frames * 4))
    audio.pcm.tone(source, nil, {sample_rate=rate,channels=2,freq_hz=1000,gain=0.3})
    local original = ipc.bytes(source, frames * 4)
    for _, output_rate in ipairs({8000,192000}) do
        local options = {format="pcm",src_sample_rate=rate,src_channels=2,sample_rate=output_rate,channels=2,bits=32}
        assert(decode(options, {original}, 137, 4096) == decode(options, {original}, #original, 8192))
    end
end
for _, format in ipairs({"g711a", "g711u"}) do
    for channels = 1, 2 do
        local opts = {format=format,src_sample_rate=8000,src_channels=channels,sample_rate=8000,channels=channels}
        local encoded = string.rep(format == "g711a" and "\xd5" or "\xff", 161 * channels)
        local expected = string.rep(string.pack("<i2", format == "g711a" and 8 or 0), 161 * channels)
        assert(decode(opts, {encoded}, 1, channels * 2) == expected)
    end
end
for _, format in ipairs({"aac", "opus"}) do
    if encoder_formats[format] and decoder_formats[format] then
    local e <close> = assert(audio.stream_encoder({format=format,sample_rate=16000,channels=1}))
    local packets = assert(e:encode(pcm))
    for _, packet in ipairs(assert(e:finish())) do packets[#packets + 1] = packet end
    local opts = {format=format,src_sample_rate=16000,src_channels=1,sample_rate=16000,channels=1}
    local small = decode(opts, packets, format == "opus" and 8192 or 1, 6)
    local large = decode(opts, packets, 8192, 4096)
    assert(small == large, "PCM changed with encoded or output slicing: " .. format)
    local frame = format == "aac" and 1024 or 320
    assert(#small == #packets * frame * 2, "codec lost final samples: " .. format)
    if format == "aac" then
        local d <close> = assert(audio.stream_decoder(opts))
        local out <close> = assert(ipc.buffer(2))
        assert(d:decode_into(packets[1]:sub(1, -2), out))
        local ok, err = d:finish()
        assert(not ok and err.code == "decode_error" and d:status().state == "failed")
        assert(d:reset())
        local consumed, produced = d:decode_into(packets[1], out)
        assert(consumed == #packets[1] and produced == 2)
        assert(d:reset())
        local value, error = d:decode_into(string.rep("x", 8), out)
        assert(value == nil and error.code == "decode_error" and d:status().state == "failed")
        assert(d:reset())
    else
        local d <close> = assert(audio.stream_decoder(opts))
        local out <close> = assert(ipc.buffer(1))
        rejected(function() return d:decode_into(packets[1], out) end)
        assert(d:status().consumed_bytes == 0)
        rejected(function() return d:decode_into(string.rep("x", 8193), out) end)
        assert(d:status().consumed_bytes == 0)
    end
    end
end
do
    local d <close> = assert(audio.stream_decoder(raw))
    local out <close> = assert(ipc.buffer(2))
    assert(d:decode_into("x", out) == 1)
    local ok, err = d:finish()
    assert(not ok and err.code == "decode_error")
    assert(d:reset())
    assert(d:decode_into(pcm:sub(1, 2), out) == 2)
end
check_resources()
return {stream_decode_complete=true}
