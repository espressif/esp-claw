-- Exercise the public decoder/analyzer/output path, including ordinary result-table GC.
local audio, storage, thread = require("audio"), require("storage"), require("thread")
local test, ipc = require("audio_test"), thread.ipc
local path = storage.join_path(storage.get_root_dir(), "audio_production.wav")
local duration_ms = 600
local format = {sample_rate = 16000, channels = 1, bits = 16}

local ok, err = pcall(function()
    do
        local enc <close> = assert(audio.encoder({path = path, sample_rate = 16000, channels = 1}))
        local chunk <close> = assert(ipc.buffer(640))
        local phase = 0
        for _ = 1, duration_ms // 20 do
            phase = audio.pcm.tone(chunk, 640, {sample_rate = 16000, freq_hz = 440, phase = phase})
            assert(enc:write(chunk, 640) == 640)
        end
        assert(enc:finish())
    end

    local source <close> = assert(audio.decoder(path, format))
    local output <close> = assert(audio.open_output(format))
    local analysis <close> = assert(audio.analyzer({sample_rate = 16000, channels = 1, fft_size = 512, hop_size = 320, bands = 16}))
    local buffer <close> = assert(ipc.buffer(640))
    collectgarbage("collect")
    local gc_before = collectgarbage("count")
    local gc_peak = gc_before
    local bytes_total, written_total, windows = 0, 0, 0
    local source_crc, output_crc = 0, 0
    local missing_before = output:status().missing_frames

    while true do
        local bytes, eof = source:read_into(buffer)
        assert(bytes, eof)
        if bytes > 0 then
            source_crc = test.crc(buffer, bytes, source_crc)
            local result = analysis:push(buffer, bytes)
            if result then
                assert(#result.bands == 16 and result.rms >= 0 and result.peak >= 0)
                windows = windows + 1
            end
            gc_peak = math.max(gc_peak, collectgarbage("count"))
            local offset = 0
            while offset < bytes do
                local written = assert(output:write_from(buffer, bytes - offset, nil, offset))
                assert(written > 0)
                offset = offset + written
            end
            output_crc = test.crc(buffer, bytes, output_crc)
            bytes_total = bytes_total + bytes
            written_total = written_total + offset
        end
        if eof then
            break
        end
    end

    local missing_after = output:status().missing_frames
    assert(output:flush())
    assert(bytes_total == duration_ms * 16000 * 2 // 1000, "production decoder lost final samples")
    assert(bytes_total == written_total and source_crc == output_crc)
    assert(windows >= duration_ms // 20 - 2, "analysis skipped ordinary result windows")
    assert(missing_after == missing_before, "production PCM underrun")
    assert(source:close() and analysis:close() and output:close())
    collectgarbage("collect")
    local gc_after = collectgarbage("count")
    assert(gc_after <= gc_peak)
end)
os.remove(path)
if not ok then
    error(err)
end
return {complete = true}
