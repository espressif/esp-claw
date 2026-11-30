local audio = require("audio")
local delay = require("delay")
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

local function wait_for_output(player, output)
    for _ = 1, 100 do
        local state = player:poll()
        assert(state.running or state.state == "idle", "playback ended before stop: " .. state.state)
        if state.state == "playing" and output:status().consumed_frames > 0 then
            assert(state.music_info and state.music_info.sample_rate == sample_rate)
            return
        end
        delay.delay_ms(20)
    end
    error("WAV playback did not reach the output")
end

local output, player
local ok, err = pcall(function()
    do
        local file <close> = assert(io.open(path, "wb"))
        assert(file:write(header))
        for _ = 1, duration_seconds do assert(file:write(pcm_second)) end
        assert(file:close())
    end
    output = assert(audio.open_output({ volume = 15 }))
    player = assert(audio.player({ output = output }))

    assert(player:play(path))
    wait_for_output(player, output)
    assert(player:stop())
    local stopped = player:poll()
    assert(stopped.state == "stopped" and not stopped.running)
    local stopped_frames = output:status().consumed_frames

    assert(player:play(path, { wait = true }))
    local finished = player:poll()
    assert(finished.state == "finished" and not finished.running)
    assert(output:status().consumed_frames > stopped_frames)

    assert(player:close())
    assert(output:close())
end)
if not ok then
    if player then pcall(player.close, player) end
    if output then pcall(output.close, output) end
    os.remove(path)
    error(err)
end
assert(os.remove(path))
print("PASS: PCM WAV stops early and replays on the same player")
