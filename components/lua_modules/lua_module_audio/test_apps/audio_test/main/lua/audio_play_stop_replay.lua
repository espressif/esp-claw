local audio = require("audio")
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
assert(audio.utils == nil and type(audio.player) == "function")
local ok, err = pcall(function()
    do
        local file <close> = assert(io.open(path, "wb"))
        assert(file:write(header))
        for _ = 1, duration_seconds do assert(file:write(pcm_second)) end
        assert(file:close())
    end
    player = assert(audio.player({gain = 0.1}))
    assert(audio.info().tracks.free == initial.tracks.free - 1)
    local pinfo = assert(player:info())
    assert(pinfo.sample_rate >= 8000 and (pinfo.channels == 1 or pinfo.channels == 2))
    assert(pinfo.bits == 16 or pinfo.bits == 32)
    assert(pinfo.bytes_per_frame == pinfo.channels * (pinfo.bits // 8))
    local bad_rate = pinfo.sample_rate == 16000 and 8000 or 16000
    local bad_tap <close> = assert(audio.spectrum({
        sample_rate = bad_rate, channels = pinfo.channels, bits = pinfo.bits, fft_size = 512, bands = 16
    }))
    assert(not pcall(player.attach_tap, player, bad_tap))
    assert(not pcall(player.attach_tap, player, {}))
    assert(player:attach_tap(nil) and player:attach_tap())
    local spectrum <close> = assert(audio.spectrum({
        sample_rate = pinfo.sample_rate, channels = pinfo.channels, bits = pinfo.bits, fft_size = 512, bands = 16
    }))
    local meter <close> = assert(audio.meter({
        sample_rate = pinfo.sample_rate, channels = pinfo.channels, bits = pinfo.bits, window_size = 320
    }))
    local manual_pcm <close> = assert(require("thread").ipc.buffer(pinfo.bytes_per_frame * 512))
    assert(player:attach_tap(spectrum) and player:attach_tap(spectrum))
    local push_v, push_err = spectrum:push(manual_pcm)
    assert(push_v == nil and push_err.code == "invalid_state")
    local live_info = audio.info()
    if live_info.tracks.free > 0 and live_info.decoders.free > 0 then
        local player2 <close> = assert(audio.player())
        local busy_v, busy_err = player2:attach_tap(spectrum)
        assert(busy_v == nil and busy_err.code == "invalid_state")
    end
    local idle_seek, idle_err = player:seek(0)
    assert(not idle_seek and idle_err.code == "invalid_state" and player:status().state == "idle")

    assert(player:play(path))
    wait_for_output(player)
    local attached_res = false
    for _ = 1, 50 do
        attached_res = spectrum:last()
        if attached_res then break end
        time.sleep_ms(20)
    end
    assert(attached_res and #attached_res.bands == 16 and attached_res.peak_db > -60)
    assert(player:attach_tap(meter))
    local meter_res = false
    for _ = 1, 50 do
        meter_res = meter:last()
        if meter_res then break end
        time.sleep_ms(20)
    end
    assert(meter_res and meter_res.rms > 0 and meter_res.rms_db > -60)
    assert(player:status().buffering == false)
    local playing_gen = player:status().generation
    assert(player:seek(500))
    assert(player:status().generation == playing_gen)
    assert(player:stop())
    assert(meter:last() == false)
    assert(player:attach_tap(nil))
    assert(spectrum:push(manual_pcm))
    assert(spectrum:reset() and spectrum:last() == false)
    assert(meter:reset() and meter:last() == false)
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
    assert(pause_evt and pause_evt.state == "paused" and pause_evt.buffering == false and player:poll() == false)
    local pause_gen = player:status().generation
    assert(player:seek(1000))
    for _ = 1, 50 do
        if player:status().state == "paused" then break end
        time.sleep_ms(20)
    end
    assert(player:status().state == "paused" and player:status().generation == pause_gen)
    assert(player:resume())
    wait_for_output(player)
    assert(player:stop())
    assert(player:play(path, {start_ms = 1000, wait = true}))
    assert(player:status().state == "finished")
    assert(player:play(path))
    wait_for_output(player)
    assert(player:attach_tap(spectrum))
    time.sleep_ms(40)
    assert(spectrum:close() and spectrum:close())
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
    assert(not pcall(player.info, player))
    assert(not pcall(player.attach_tap, player, nil))
    assert(wait.any({player}, 0)[player])
    assert(audio.info().tracks.free == initial.tracks.free)
    assert(audio.info().decoders.free == initial.decoders.free)

    -- Verify player creation with options, HTTP metadata propagation, and clean quota release.
    do
        local file <close> = assert(io.open(path, "wb"))
        assert(file:write(header))
        for _ = 1, duration_seconds do assert(file:write(pcm_second)) end
        assert(file:close())
        local p2 <close> = assert(audio.player())
        assert(p2:status().background == nil)
        assert(p2:play(path, {loop = true, timeout_ms = 2000, headers = {["X-Test"] = "1"}}))
        wait_for_output(p2)
        assert(p2:status().uri == "file://" .. path)
        assert(p2:stop())
    end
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
