-- Run with timeout_ms=0. Audio is counted in RAM without recording to DATA.
local audio, ipc = require("audio"), require("thread").ipc
local opts = args or {}
local input = assert(audio.open_input({sample_rate=16000, channels=1, bits=16}))
local buf = assert(ipc.buffer(640))
local info = input:info()
assert(info.sample_rate == 16000 and info.channels == 1 and info.bits == 16)
local expected = (opts.seconds or 1800) * 50
local received = 0
for _ = 1, expected do
    local filled = 0
    while filled < 640 do
        local n = assert(input:read_into(buf, 640 - filled, 1000))
        assert(n > 0, "PCM capture timed out")
        filled, received = filled + n, received + n
    end
end
local dropped = input:status().dropped_bytes
assert(dropped == 0, "PCM data lost under normal load")
ipc.wait({}, 2000)
local overrun = input:status().dropped_bytes
assert(input:close())
assert(overrun > dropped, "slow consumer did not report an overrun")
return {received_bytes=received, blocks=expected, dropped_bytes=dropped, slow_consumer_dropped_bytes=overrun}
