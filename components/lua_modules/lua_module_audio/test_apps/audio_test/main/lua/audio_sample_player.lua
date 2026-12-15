-- Preserve voice identity and DSP behavior while sharing the common PCM sink.
local audio, utils = require("audio"), require("audio").utils
local ipc, time, storage = require("thread").ipc, require("time"), require("storage")
local initial = audio.info()
local function rejected(fn)
    local ok, value = pcall(fn)
    assert(not ok or value == nil, "expected rejection")
end
local function new_sample_player(rate, opts)
    opts = opts or {}
    opts.source_rate = rate
    opts.gain = 0.1
    return assert(audio.sample_player(opts))
end
for _, rate in ipairs({8000, 16000, 44100, 48000}) do
    local player <close> = new_sample_player(rate, {max_voices = 6, attack_ms = 4, release_ms = 15})
    rejected(function() return player:start() end)
    rejected(function() return player:load(1, "x") end)
    assert(player:load(1, string.rep("\0\0", rate)))
    local small <close> = assert(ipc.buffer(2))
    assert(player:load(2, small))
    rejected(function() return player:load(1, "\0\0") end)
    rejected(function() return player:trigger(1) end)
    assert(player:start())
    rejected(function() return player:start() end)
    rejected(function() return player:load(3, "\0\0") end)
    rejected(function() return player:trigger(99) end)
    rejected(function() return player:trigger(1, {gain = -1}) end)
    rejected(function() return player:trigger(1, {rate = 0 / 0}) end)
    for i = 1, 6 do assert(player:trigger(1, {gain = 0.5, delay_ms = i * 2, rate = i % 2 == 0 and 2 or 0.5})) end
    assert(player:set_gain(0.2))
    time.sleep_ms(100)
    local stats = player:status()
    assert(stats.active_voices == 6 and stats.rendered_blocks > 0 and stats.error == "ESP_OK")
    -- A second instance owns a separate track and cannot release this one's sink.
    local other <close> = new_sample_player(rate)
    assert(other:load(1, "\0\0") and other:start() and other:close())
    assert(audio.info().tracks.free == initial.tracks.free - 1)
    assert(player:clear())
    time.sleep_ms(100)
    assert(player:status().active_voices == 0)
    local loop = assert(player:trigger(2, {loop = true}))
    time.sleep_ms(100)
    assert(player:status().active_voices == 1, "one-frame sample did not loop")
    assert(player:stop(loop))
    time.sleep_ms(100)
    assert(player:status().active_voices == 0)
    assert(player:close() and player:close())
    assert(audio.info().tracks.free == initial.tracks.free)
end
for _, opts in ipairs({{max_voices = 17}, {limit_threshold = 1}, {limit_threshold = 0 / 0}, {sample_budget_bytes = 1}}) do
    rejected(function() return audio.sample_player(opts) end)
end
do
    local budget <close> = new_sample_player(16000, {sample_budget_bytes = 4})
    assert(budget:load(1, "\0\0\0\0"))
    local ok, err = budget:load(2, "\0\0")
    assert(ok == nil and err.code == "no_memory")
end

-- Stopping an expired/stolen handle must never stop the replacement voice.
local voices <close> = new_sample_player(16000, {max_voices = 2})
assert(voices:load(1, string.rep("\0\0", 16000 * 3)) and voices:start())
local first, second = assert(voices:trigger(1)), assert(voices:trigger(1))
assert(type(first) == "userdata" and first ~= second)
time.sleep_ms(100)
assert(voices:status().active_voices == 2)
assert(voices:stop(first))
time.sleep_ms(100)
assert(voices:status().active_voices == 1)
assert(voices:stop(first))
local replacement, newest = assert(voices:trigger(1)), assert(voices:trigger(1))
assert(voices:stop(second))
time.sleep_ms(100)
assert(voices:status().active_voices == 2, "stale handle stopped a stolen slot")
assert(voices:clear())
local pending = assert(voices:trigger(1, {delay_ms = 100}))
assert(voices:stop(pending))
time.sleep_ms(250)
assert(voices:status().active_voices == 0)
local expired = assert(voices:trigger(1, {duration_ms = 40}))
time.sleep_ms(150)
assert(voices:status().active_voices == 0)
local survivor = assert(voices:trigger(1))
assert(voices:stop(expired) and voices:stop(replacement) and voices:stop(newest))
time.sleep_ms(100)
assert(voices:status().active_voices == 1, "clear reused handle IDs")
do
    local other <close> = new_sample_player(16000)
    rejected(function() return other:stop(survivor) end)
end

-- BGM, polyphonic SFX and an application PCM output coexist on three tracks.
local path = storage.join_path(storage.get_root_dir(), "bgm-sfx.wav")
local pcm = string.rep("\0\0", 16000 * 3)
local header = string.pack("<c4I4c4c4I4I2I2I4I4I2I2c4I4", "RIFF", 36 + #pcm, "WAVE", "fmt ", 16, 1, 1, 16000, 32000, 2, 16, "data", #pcm)
do
    local file <close> = assert(io.open(path, "wb"))
    assert(file:write(header, pcm))
end
do
    local bgm <close> = assert(utils.player({gain = 0.1}))
    assert(bgm:play(path))
    local output <close> = assert(audio.open_output({sample_rate = 16000, channels = 1}))
    assert(audio.info().tracks.free == initial.tracks.free - 3)
    local tone <close> = assert(ipc.buffer(640))
    audio.pcm.tone(tone, 640, {sample_rate = 16000, freq_hz = 880, gain = 0.01})
    assert(output:write_from(tone) == 640 and output:flush())
    assert(bgm:status().running and voices:status().error == "ESP_OK")
    assert(bgm:stop())
end
assert(os.remove(path))
assert(voices:stop(survivor))
time.sleep_ms(100)
assert(voices:status().active_voices == 0)
assert(voices:close())
rejected(function() return voices:stop(survivor) end)
assert(audio.info().tracks.free == initial.tracks.free)
-- Finalizers join native workers before releasing PCM and tracks.
for _ = 1, 3 do
    do
        local player = new_sample_player(16000)
        assert(player:load(1, "\0\0") and player:start())
        assert(player:trigger(1, {loop = true}))
    end
    collectgarbage("collect")
    assert(audio.info().tracks.free == initial.tracks.free)
end
print("SAMPLE PLAYER PASS formats, handles, loops, budgets and shared sinks")
