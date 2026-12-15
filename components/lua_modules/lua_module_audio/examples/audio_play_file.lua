local utils = require("audio").utils
local storage = require("storage")

local path = storage.join_path(storage.get_root_dir(), "static/test.mp3")
local player <close> = assert(utils.player({gain = 0.9}))
assert(player:play(path, {wait = true}))
assert(player:status().state == "finished")
