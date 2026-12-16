local audio = require("audio")
local ipc = require("thread").ipc
local audio_test = require("audio_test")
local storage = require("storage")

local function assert_equal(expected, actual, message)
    if expected ~= actual then
        error(string.format("%s: expected=%s actual=%s", message, tostring(expected), tostring(actual)))
    end
end

local function expect_error(fn, needle)
    local ok, a, b = pcall(fn)
    assert(not ok or a == nil, "expected failure")
    local text = ok and (type(b) == "table" and (b.code .. " " .. b.message) or tostring(b)) or tostring(a)
    assert(not needle or text:find(needle, 1, true), "unexpected error: " .. text)
end

local cases = {}

function cases.invalid_args()
    assert(audio.utils == nil)
    expect_error(function() return audio.open_output("invalid") end, "table")
    expect_error(function() return audio.output_volume(101) end, "volume")
    expect_error(function() return audio.output_mute("yes") end, "boolean")
    expect_error(function() return audio.input_mute(1) end, "boolean")
    expect_error(function() return audio.open_input({bits = 12}) end)
end

function cases.output_device()
    local volume = assert(audio.output_volume())
    local muted = audio.output_mute()
    assert(type(muted) == "boolean")
    assert(audio.output_mute(true) and audio.output_mute() == true)
    assert(audio.output_mute(muted) and audio.output_mute() == muted)
    local output <close> = assert(audio.open_output({sample_rate = 16000, channels = 1}))
    assert(output:info().sample_rate == 16000)
    assert(audio.output_volume(35))
    assert_equal(35, audio.output_volume(), "hardware volume")
    assert(output:set_gain(0.5))
    assert_equal(128, output:write(string.rep("\0", 128)), "written bytes")
    assert(output:drain())
    assert(audio_test.wait_output(128), "timed out waiting for mixer output")
    assert(audio.output_volume(volume))
end

function cases.input_device()
    local input <close> = assert(audio.open_input({sample_rate = 16000, channels = 1}))
    assert(input:info().sample_rate == 16000 and input:info().channels == 1)
    local gain = assert(audio.input_gain())
    local muted = audio.input_mute()
    assert(type(muted) == "boolean")
    assert(audio.input_mute(true) and audio.input_mute() == true)
    assert(audio.input_mute(muted) and audio.input_mute() == muted)
    assert(audio.input_gain(25))
    assert_equal(25, audio.input_gain(), "hardware input gain")
    assert(input:set_gain(0))
    assert(input:read(64) == string.rep("\0", 64))
    assert(audio_test.stats().input_read_bytes >= 64, "the capture hub read nothing")
    assert(audio.input_gain(gain))
end

function cases.player_lifecycle()
    local initial = audio.info().tracks.free
    local player <close> = assert(audio.player())
    local output <close> = assert(audio.open_output())
    assert(audio.info().tracks.free == initial - 2)
    assert(output:close())
    assert(audio.info().tracks.free == initial - 1)
    assert(player:close())
    assert(audio.info().tracks.free == initial)
end

function cases.meter_spectrum()
    local initial = audio.info().inputs.free
    local fmt = {sample_rate = 16000, channels = 1, bits = 16}
    local input <close> = assert(audio.open_input(fmt))
    local meter <close> = assert(audio.meter({sample_rate = 16000, window_size = 320}))
    local spectrum <close> = assert(audio.spectrum({sample_rate = 16000, fft_size = 512, bands = 16}))
    local buf <close> = assert(ipc.buffer(640))
    assert(input:clear())
    local remaining = 16000 * 200 // 1000 * 2
    local level, spec = false, false
    while remaining > 0 do
        local n = assert(input:read_into(buf, remaining < 640 and remaining or 640))
        if n > 0 then
            level = assert(meter:push(buf, n) ~= nil) and meter:last() or level
            spec = assert(spectrum:push(buf, n) ~= nil) and spectrum:last() or spec
            remaining = remaining - n
        end
    end
    assert(level and level.rms >= 0 and level.peak >= 0 and level.rms_db <= 0 and level.peak_db <= 0)
    assert(spec and #spec.bands == 16 and spec.peak_freq_hz >= 0 and spec.peak_db <= 0)
    local edges = assert(spectrum:info().band_edges_hz)
    assert(#edges == 17 and edges[1] > 0 and edges[17] <= 8000)
    for i = 2, #edges do
        assert(edges[i] > edges[i - 1])
    end
    assert(input:close())
    assert(audio.info().inputs.free == initial)
end

function cases.record_wav()
    local initial = audio.info().inputs.free
    local path = storage.join_path(storage.get_root_dir(), "rec.wav")
    local fmt = {sample_rate = 16000, channels = 1, bits = 16}
    local input <close> = assert(audio.open_input(fmt))
    local writer <close> = assert(audio.writer(path, {input = fmt}))
    assert(writer:info().path == path and writer:info().format == "wav")
    local buf <close> = assert(ipc.buffer(640))
    assert(input:clear())
    local remaining = 592 * 2
    while remaining > 0 do
        local n = assert(input:read_into(buf, remaining < 640 and remaining or 640))
        if n > 0 then
            assert(writer:write(buf, n) == n)
            remaining = remaining - n
        end
    end
    local info = assert(writer:finish())
    assert_equal(path, info.path, "record path")
    assert_equal(37, info.duration_ms, "record duration")
    assert_equal(592, info.input_frames, "record frames")
    assert_equal(1228, info.bytes, "record bytes")
    assert(info.format == "wav" and info.padding_frames == 0)
    local file <close> = assert(io.open(path, "rb"))
    local header = assert(file:read(44))
    assert_equal("RIFF", header:sub(1, 4), "wav header")
    assert_equal(1184, string.unpack("<I4", header, 41), "PCM bytes")
    assert(input:close())
    assert(audio.info().inputs.free == initial)
end

local fn = assert(cases[args.case], "unknown case: " .. tostring(args.case))
fn()
return args.case .. " ok"
