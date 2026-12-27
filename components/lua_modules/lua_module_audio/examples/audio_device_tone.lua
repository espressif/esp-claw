local audio = require("audio")
local ipc = require("thread").ipc

print("[audio_device_tone] hardware volume: " .. tostring(assert(audio.output_volume())))
local format = {sample_rate = 16000, channels = 1, bits = 16}
local output <close> = assert(audio.open_output(format))
local block = (format.sample_rate // 50) * output:info().bytes_per_frame
local buf <close> = assert(ipc.buffer(block))
for _, note in ipairs({{523, 400}, {659, 400}, {784, 500}}) do
    local phase = 0
    for _ = 1, note[2] // 20 do
        phase = audio.pcm.tone(buf, block, {sample_rate = format.sample_rate, freq_hz = note[1], gain = 0.2, phase = phase})
        assert(output:write(buf, block) == block)
    end
end
assert(output:drain())
