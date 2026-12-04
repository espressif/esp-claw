local audio = require("audio")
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
    local text = ok and tostring(b) or tostring(a)
    assert(not needle or text:find(needle, 1, true), "unexpected error: " .. text)
end

local function desc(volume)
    return {sample_rate = 48000, channels = 2, bits = 16, volume = volume}
end

local function check_info(info, role)
    assert_equal(role, info.role, "role")
    assert_equal(true, info.opened, "opened")
    assert_equal(48000, info.sample_rate, "sample rate")
    assert_equal(2, info.channels, "channels")
    assert_equal(16, info.bits, "bits")
    assert_equal(4, info.bytes_per_frame, "frame bytes")
end

local cases = {}

function cases.invalid_args()
    expect_error(function() return audio.open_output("invalid") end, "expected opts")
    expect_error(function() return audio.open_output({volume = 101}) end, "volume")
    expect_error(function() return audio.open_input({bits = 12}) end)
end

function cases.output_device()
    -- open_output() options do not configure the device; set_volume() does.
    local output = assert(audio.open_output())
    check_info(output:info(), "output")
    assert(output:set_volume(35))
    assert_equal(35, output:get_volume(), "initial volume")
    assert(output:set_volume(72))
    assert_equal(72, output:get_volume(), "updated volume")
    assert(output:set_mute(true))
    assert(output:set_mute(false))
    assert(output:write(string.rep("\0", 128)))
    assert(output:play_tone(440, 20))
    assert(audio_test.wait_output(128), "timed out waiting for mixer output")
    assert(output:close())
end

function cases.input_device()
    local input = assert(audio.open_input(desc(55)))
    check_info(input:info(), "input")
    assert_equal(55, input:get_volume(), "input volume")
    assert(input:set_volume(25))
    assert_equal(25, input:get_volume(), "updated input volume")
    assert_equal(64, #assert(input:read(64)), "input read size")
    assert(audio_test.stats().input_read_bytes >= 64, "the capture hub read nothing")
    assert(input:close())
end

function cases.player_lifecycle()
    local output = assert(audio.open_output())
    local player = assert(audio.player({output = output}))
    assert_equal(true, output:info().opened, "output remains open")
    expect_error(function() return output:close() end, "busy")
    assert(player:close())
    assert(output:close())
end

function cases.analyzer()
    local input = assert(audio.open_input(desc(50)))
    local analyzer = assert(audio.analyzer({input = input}))
    local level = analyzer:read_level({duration_ms = 20})
    assert(level.rms >= 0 and level.peak >= 0, "level")
    local spectrum = analyzer:read_spectrum({fft_size = 64, bands = 8})
    assert_equal(64, spectrum.fft_size, "fft size")
    assert_equal(8, spectrum.band_count, "band count")
    assert_equal(8, #spectrum.bands, "bands length")
    assert(spectrum.sample_rate > 0, "spectrum sample rate")
    assert(analyzer:close())
    assert(input:close())
end

function cases.recorder_wav()
    local input = assert(audio.open_input(desc(50)))
    local recorder = assert(audio.recorder({input = input}))
    local path = storage.join_path(storage.get_root_dir(), "rec.wav")
    local info = assert(recorder:record(path, {duration_ms = 20, sample_rate = 16000, channels = 1, bits = 16}))
    assert_equal(path, info.path, "record path")
    assert_equal(20, info.duration_ms, "record duration")
    assert(info.bytes > 0, "record bytes")
    assert_equal(16000, info.format.sample_rate, "record sample rate")
    assert_equal(1, info.format.channels, "record channels")
    assert_equal(16, info.format.bits, "record bits")
    local file <close> = assert(io.open(path, "rb"))
    assert_equal("RIFF", file:read(4), "wav header")
    assert(recorder:close())
    assert(input:close())
end

local fn = assert(cases[args.case], "unknown case: " .. tostring(args.case))
fn()
return args.case .. " ok"
