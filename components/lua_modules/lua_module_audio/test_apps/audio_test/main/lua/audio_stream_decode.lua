-- Encoded slicing and small PCM destinations must preserve every complete frame.
local audio, ipc = require("audio"), require("thread").ipc
local test = require("audio_test")
local before, resources = test.stats(), audio.info()
local encoder_formats, decoder_formats = {}, {}
for _, fmt in ipairs(resources.capabilities.encoder_formats) do encoder_formats[fmt] = true end
for _, fmt in ipairs(resources.capabilities.decoder_formats) do decoder_formats[fmt] = true end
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
    local d <close> = assert(audio.decoder(options))
    local dinfo = assert(d:info())
    assert(dinfo.format == options.format and dinfo.output.sample_rate == options.output.sample_rate)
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
            assert(produced % dinfo.output.bytes_per_frame == 0)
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
    assert(status.eof and status.state == "finished" and status.pending_encoded_bytes == 0 and status.format == nil)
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
                local config = {format=kind,input={sample_rate=rate,channels=channels}}
                if kind == "opus" then config.frame_ms = duration end
                local encoder <close> = assert(audio.encoder(config))
                local packets = assert(encoder:encode(buffer))
                for _, packet in ipairs(assert(encoder:finish())) do packets[#packets + 1] = packet end
                local options = {format=kind,input={sample_rate=rate,channels=channels},output={sample_rate=16000,channels=1}}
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
                local options = {format="opus",input={sample_rate=48000,channels=channels},output={sample_rate=rate,channels=channels}}
                local small = decode(options, {packet}, #packet, 60)
                assert(small == decode(options, {packet}, #packet, 4096))
                assert(#small == rate * 120 // 1000 * channels * 2, "120 ms packet lost PCM")
            end
        end
    end
    check_resources()
    return {stream_decode_matrix_complete=true}
end

for _, opts in ipairs({
    {}, {format="wav"}, {format="opus"}, {format="pcm",input={sample_rate=16000}},
    {format="g711a",input={sample_rate=16000,channels=1}}, {format="aac",path="ignored.aac"},
}) do
    rejected(function() return audio.decoder(opts) end)
end
local pcm_buffer <close> = assert(ipc.buffer(3202))
audio.pcm.tone(pcm_buffer, 3202, {sample_rate=16000, freq_hz=1000, gain=0.3})
local pcm = ipc.bytes(pcm_buffer, 3202)
local raw = {format="pcm",input={sample_rate=16000,channels=1},output={sample_rate=16000,channels=1}}
assert(decode(raw, {pcm}, 1, 3) == pcm)
do
    local d <close> = assert(audio.decoder(raw))
    local out <close> = assert(ipc.buffer(1024))
    local c1, p1 = assert(d:decode_into(pcm_buffer, out, 640))
    assert(c1 == 640 and p1 == 640 and ipc.bytes(out, 640) == pcm:sub(1, 640))
end
local converted = {format="pcm",input={sample_rate=16000,channels=1},output={sample_rate=48000,channels=2,bits=32}}
assert(decode(converted, {pcm}, 17, 24) == decode(converted, {pcm}, #pcm, 4096))
for _, rate in ipairs({8000,11025,192000}) do
    local frames = math.min(9454, 4096 * rate // 192000)
    local source <close> = assert(ipc.buffer(frames * 4))
    audio.pcm.tone(source, nil, {sample_rate=rate,channels=2,freq_hz=1000,gain=0.3})
    local original = ipc.bytes(source, frames * 4)
    for _, output_rate in ipairs({8000,192000}) do
        local options = {format="pcm",input={sample_rate=rate,channels=2},output={sample_rate=output_rate,channels=2,bits=32}}
        assert(decode(options, {original}, 137, 4096) == decode(options, {original}, #original, 8192))
    end
end
for _, format in ipairs({"g711a", "g711u"}) do
    for channels = 1, 2 do
        local opts = {format=format,input={sample_rate=8000,channels=channels},output={sample_rate=8000,channels=channels}}
        local encoded = string.rep(format == "g711a" and "\xd5" or "\xff", 161 * channels)
        local expected = string.rep(string.pack("<i2", format == "g711a" and 8 or 0), 161 * channels)
        assert(decode(opts, {encoded}, 1, channels * 2) == expected)
    end
end
for _, format in ipairs({"aac", "opus"}) do
    if encoder_formats[format] and decoder_formats[format] then
    local e <close> = assert(audio.encoder({format=format,input={sample_rate=16000,channels=1}}))
    local packets = assert(e:encode(pcm))
    for _, packet in ipairs(assert(e:finish())) do packets[#packets + 1] = packet end
    local opts = {format=format,input={sample_rate=16000,channels=1},output={sample_rate=16000,channels=1}}
    local small = decode(opts, packets, format == "opus" and 8192 or 1, 6)
    local large = decode(opts, packets, 8192, 4096)
    assert(small == large, "PCM changed with encoded or output slicing: " .. format)
    local frame = format == "aac" and 1024 or 320
    assert(#small == #packets * frame * 2, "codec lost final samples: " .. format)
    if format == "aac" then
        local d <close> = assert(audio.decoder(opts))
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
        local d <close> = assert(audio.decoder(opts))
        local out <close> = assert(ipc.buffer(1))
        rejected(function() return d:decode_into(packets[1], out) end)
        assert(d:status().consumed_bytes == 0)
        rejected(function() return d:decode_into(string.rep("x", 8193), out) end)
        assert(d:status().consumed_bytes == 0)
    end
    end
end
if decoder_formats.mp3 then
    local b64_alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/"
    local b64_map = {}
    for i = 1, #b64_alphabet do b64_map[b64_alphabet:sub(i, i)] = i - 1 end
    local function decode_b64(src)
        local out, acc, bits = {}, 0, 0
        for i = 1, #src do
            local ch = src:sub(i, i)
            if ch == "=" then break end
            local val = b64_map[ch]
            if val then
                acc = (acc << 6) | val
                bits = bits + 6
                if bits >= 8 then
                    bits = bits - 8
                    out[#out + 1] = string.char((acc >> bits) & 0xff)
                end
            end
        end
        return table.concat(out)
    end
    local mp3_sample = decode_b64(
        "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")
    local mp3_opts = {format = "mp3", output = {sample_rate = 16000, channels = 1}}
    local small = decode(mp3_opts, {mp3_sample}, 7, 128)
    local large = decode(mp3_opts, {mp3_sample}, #mp3_sample, 4096)
    assert(#small > 0 and small == large, "MP3 PCM changed with slicing")
end
do
    local d <close> = assert(audio.decoder(raw))
    local out <close> = assert(ipc.buffer(2))
    assert(d:decode_into("x", out) == 1)
    local ok, err = d:finish()
    assert(not ok and err.code == "decode_error")
    assert(d:reset())
    assert(d:decode_into(pcm:sub(1, 2), out) == 2)
end
check_resources()
return {stream_decode_complete=true}
