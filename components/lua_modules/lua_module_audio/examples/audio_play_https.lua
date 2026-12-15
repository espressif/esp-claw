local utils = require("audio").utils
local time = require("time")

local uri = "https://lhttp.qingting.fm/live/20071/64k.mp3"
local player <close> = assert(utils.player({gain = 0.7}))
assert(player:play(uri))
local played = false
for _ = 1, 60 do
    local status = assert(player:status())
    assert(status.running, "stream ended: " .. status.last_error)
    played = played or status.state == "playing"
    time.sleep_ms(500)
end
assert(played and player:stop())
assert(player:status().state == "stopped")
