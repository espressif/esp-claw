local audio = require("audio")
local utils = require("audio").utils
local wait = require("wait")
local time = require("time")
local runtime = require("runtime")
local storage = require("storage")

local path = storage.join_path(storage.get_root_dir(), "audio-stop-replay-" .. runtime.context().job_id .. ".wav")
local sample_rate = 16000
local duration_seconds = 3
local bytes_per_sample = 2
local half_period_samples = 20
local period = string.pack("<i2", 1200):rep(half_period_samples) ..
    string.pack("<i2", -1200):rep(half_period_samples)
local pcm_second = period:rep(sample_rate // (2 * half_period_samples))
local pcm_bytes = #pcm_second * duration_seconds
local header = string.pack("<c4I4c4c4I4I2I2I4I4I2I2c4I4",
    "RIFF", 36 + pcm_bytes, "WAVE", "fmt ", 16, 1, 1, sample_rate,
    sample_rate * bytes_per_sample, bytes_per_sample, 16, "data", pcm_bytes)

local function wait_for_output(player)
    for _ = 1, 100 do
        local state = player:status()
        assert(state.running or state.state == "idle", "playback ended before stop: " .. state.state)
        if state.state == "playing" and state.track.consumed_frames > 0 then
            assert(state.music_info and state.music_info.sample_rate == sample_rate)
            return
        end
        time.sleep_ms(20)
    end
    error("WAV playback did not reach the output")
end

local player
local initial = audio.info()
assert(audio.player == nil and require("audio").utils == utils)
local ok, err = pcall(function()
    do
        local file <close> = assert(io.open(path, "wb"))
        assert(file:write(header))
        for _ = 1, duration_seconds do assert(file:write(pcm_second)) end
        assert(file:close())
    end
    player = assert(utils.player({gain = 0.1}))
    assert(audio.info().tracks.free == initial.tracks.free - 1)
    local idle_seek, idle_err = player:seek(0)
    assert(not idle_seek and idle_err.code == "invalid_state" and player:status().state == "idle")

    assert(player:play(path))
    wait_for_output(player)
    assert(player:stop())
    local stopped = player:status()
    assert(stopped.state == "stopped" and not stopped.running)
    local stopped_seek, stopped_err = player:seek(0)
    assert(not stopped_seek and stopped_err.code == "invalid_state" and player:status().state == "stopped")
    local stopped_frames = stopped.track.consumed_frames

    assert(player:play(path, { wait = true }))
    local finished = player:status()
    assert(finished.state == "finished" and not finished.running)
    assert(finished.track.consumed_frames > stopped_frames)
    assert(finished.track.queued_bytes == 0 and finished.track.in_flight_bytes == 0)

    assert(player:play(path))
    wait_for_output(player)
    assert(player:play(path))
    wait_for_output(player)
    while player:poll() do end
    assert(player:pause() and player:status().state == "paused")
    local pause_evt = player:poll()
    assert(pause_evt and pause_evt.state == "paused" and player:poll() == false)
    assert(player:seek(1000))
    for _ = 1, 50 do
        if player:status().state == "paused" then break end
        time.sleep_ms(20)
    end
    assert(player:status().state == "paused")
    assert(player:resume())
    wait_for_output(player)
    assert(player:stop())
    -- A source shorter than one converter block still drains and restarts correctly.
    local short = pcm_second:sub(1, 642)
    local short_header = string.pack("<c4I4c4c4I4I2I2I4I4I2I2c4I4",
        "RIFF", 36 + #short, "WAVE", "fmt ", 16, 1, 1, sample_rate,
        sample_rate * bytes_per_sample, bytes_per_sample, 16, "data", #short)
    do
        local file <close> = assert(io.open(path, "wb"))
        assert(file:write(short_header, short))
    end
    assert(player:play(path, {wait = true}))
    assert(player:status().state == "finished")
    while player:poll() do end
    assert(player:play(path, {loop = true}))
    local loops = 0
    for _ = 1, 100 do
        assert(wait.any({player}, 2000)[player])
        local event = player:poll()
        assert(event and event.state ~= "error")
        if event.state == "preparing" then loops = loops + 1 end
        if loops >= 3 then break end
    end
    assert(loops >= 3, "loop never restarted the media engine")
    assert(player:status().loop)
    assert(player:stop())
    time.sleep_ms(100)
    local stopped_generation = player:status().generation
    assert(player:status().state == "stopped" and not player:status().running)
    while player:poll() do end
    time.sleep_ms(100)
    assert(player:poll() == false, "an old loop event survived stop")
    assert(player:status().generation == stopped_generation)
    assert(player:close() and player:close())
    assert(wait.any({player}, 0)[player])
    assert(audio.info().tracks.free == initial.tracks.free)
    assert(audio.info().decoders.free == initial.decoders.free)
end)
if not ok then
    if player then pcall(player.close, player) end
    os.remove(path)
    error(err)
end
assert(os.remove(path))
print("PASS: PCM WAV stops early and replays on the same player")
