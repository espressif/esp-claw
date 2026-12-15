local audio = require("audio")
local utils = require("audio").utils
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
    expect_error(function() return audio.open_output("invalid") end, "table")
    expect_error(function() return audio.set_output_volume(101) end, "volume")
    expect_error(function() return audio.open_input({bits = 12}) end)
end

function cases.output_device()
    local volume = assert(audio.get_output_volume())
    local output <close> = assert(audio.open_output({sample_rate = 16000, channels = 1}))
    assert(output:info().sample_rate == 16000)
    assert(audio.set_output_volume(35))
    assert_equal(35, audio.get_output_volume(), "hardware volume")
    assert(output:set_gain(0.5))
    assert_equal(128, output:write(string.rep("\0", 128)), "written bytes")
    assert(output:flush())
    assert(audio_test.wait_output(128), "timed out waiting for mixer output")
    assert(audio.set_output_volume(volume))
end

function cases.input_device()
    local input <close> = assert(audio.open_input({sample_rate = 16000, channels = 1}))
    assert(input:info().sample_rate == 16000 and input:info().channels == 1)
    local gain = assert(audio.get_input_gain())
    assert(audio.set_input_gain(25))
    assert_equal(25, audio.get_input_gain(), "hardware input gain")
    assert(input:set_gain(0))
    assert(input:read(64) == string.rep("\0", 64))
    assert(audio_test.stats().input_read_bytes >= 64, "the capture hub read nothing")
    assert(audio.set_input_gain(gain))
end

function cases.player_lifecycle()
    local initial = audio.info().tracks.free
    local player <close> = assert(utils.player())
    local output <close> = assert(audio.open_output())
    assert(audio.info().tracks.free == initial - 2)
    assert(output:close())
    assert(audio.info().tracks.free == initial - 1)
    assert(player:close())
    assert(audio.info().tracks.free == initial)
end

function cases.analyzer()
    local initial = audio.info().inputs.free
    expect_error(function() utils.measure(1) end, "window")
    local result = assert(utils.measure(200, {fft_size = 512, bands = 16}))
    assert(result.rms >= 0 and result.peak >= 0 and #result.bands == 16)
    assert(result.fft_size == 512 and result.sample_rate == 16000)
    assert(audio.info().inputs.free == initial)
end

function cases.record_wav()
    local initial = audio.info().inputs.free
    local path = storage.join_path(storage.get_root_dir(), "rec.wav")
    local info = assert(utils.record(path, 37))
    assert_equal(path, info.path, "record path")
    assert_equal(37, info.duration_ms, "record duration")
    assert_equal(592, info.input_frames, "record frames")
    assert_equal(1228, info.bytes, "record bytes")
    assert(info.format == "wav" and info.padding_frames == 0)
    local file <close> = assert(io.open(path, "rb"))
    local header = assert(file:read(44))
    assert_equal("RIFF", header:sub(1, 4), "wav header")
    assert_equal(1184, string.unpack("<I4", header, 41), "PCM bytes")
    assert(audio.info().inputs.free == initial)
end

local fn = assert(cases[args.case], "unknown case: " .. tostring(args.case))
fn()
return args.case .. " ok"
