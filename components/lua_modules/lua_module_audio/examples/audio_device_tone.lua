local audio = require("audio")
local utils = require("audio").utils

print("[audio_device_tone] hardware volume: " .. tostring(assert(audio.get_output_volume())))
for _, note in ipairs({{523, 400}, {659, 400}, {784, 500}}) do
    assert(utils.play_tone(note[1], note[2], {gain = 0.2}))
end
