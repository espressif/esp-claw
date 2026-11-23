local audio = require("audio")
local delay = require("delay")

local uri = "https://lhttp.qingting.fm/live/20071/64k.mp3"
local output = assert(audio.open_output({ volume = 70 }))
local player = assert(audio.player({ output = output }))

local ok, err = xpcall(function()
    local info = output:info()
    print(string.format("[audio_play_https] output=%dHz/%dch/%dbit uri=%s", info.sample_rate, info.channels, info.bits, uri))
    assert(player:play(uri))
    local played = false
    local poll_ms = 500
    for _ = 1, 30000 // poll_ms do
        local state = player:poll().state
        assert(state == "preparing" or state == "playing", "unexpected playback state: " .. state)
        played = played or state == "playing"
        delay.delay_ms(poll_ms)
    end
    assert(played, "expected the HTTPS stream to start")
    assert(player:stop())
    local state = player:poll()
    print("[audio_play_https] state=" .. tostring(state.state))
    assert(state.state == "stopped", "expected playback to stop")
end, tostring)

pcall(function() player:close() end)
pcall(function() output:close() end)
if not ok then
    error(err)
end
