-- Pass {jpeg="/system/.../fixture.jpg", seconds=600} to a job with an unlimited timeout.
-- Two JPEG buffers circulate between two independent VMs. The optional test probe
-- compares native addresses at each handoff without exposing addresses to Lua.
local image, thread = require("image"), require("thread")
local runtime, system = require("runtime"), require("system")
local ipc, opts = thread.ipc, args or {}
local ctx = runtime.context()
local probe = opts.probe and require("frame_probe")
local inbox = {depth=2, item_size=8}

local function terminal(watch)
    assert(ipc.wait({watch})[watch] == "terminal")
    local result = assert(watch:result())
    assert(result.status == "done", result.error and result.error.message or result.status)
    return result.value
end

if opts.role == "echo" then
    local upstream = assert(ipc.open(opts.parent))
    local received = 0
    while true do
        local ready = assert(ipc.wait({"inbox", "cancel"}))
        if ready.inbox then
            local frame <close> = assert(image.receive_frame())
            local info = frame:info()
            assert(info.valid and info.pixel_format == "JPEG" and info.width == 640 and info.height == 480)
            if probe then assert(probe.identify(frame) == received % 2 + 1) end
            assert(frame:send(upstream))
            assert(not frame:info().valid)
            received = received + 1
        elseif ready.cancel then
            return {received=received, peak_queued=ipc.self():stats().peak_queued}
        end
    end
end

-- A normal script launch does not provision an inbox. Start the producer with one.
if opts.role ~= "producer" then
    local producer = assert(thread.start(ctx.script_path, {
        role="producer", jpeg=assert(opts.jpeg, "supply a 640x480 JPEG path"),
        seconds=opts.seconds, probe=opts.probe
    }, {inbox=inbox, watch=true, timeout_ms=0}))
    return terminal(producer.watch)
end

local seconds = math.tointeger(opts.seconds or 600)
assert(seconds and seconds >= 1 and seconds <= 1800)
local frames, frame_bytes = {}, 0
for slot = 1, 2 do
    local frame = image.load_file(assert(opts.jpeg))
    local info = frame:info()
    assert(info.valid and info.width == 640 and info.height == 480 and info.pixel_format == "JPEG")
    assert(info.bytes > 0 and (slot == 1 or info.bytes == frame_bytes))
    frames[slot], frame_bytes = frame, info.bytes
    if probe then probe.remember(frame, slot) end
end

local peer = assert(thread.start(ctx.script_path, {role="echo", parent=ctx.job_id, probe=opts.probe},
    {inbox=inbox, watch=true, timeout_ms=0}))
local tx = assert(ipc.open(peer.job_id))
local offered_fps, batch_ms = 20, 100
local started, returned = system.millis(), 0
while system.millis() - started < seconds * 1000 do
    for slot = 1, 2 do
        assert(frames[slot]:send(tx))
        assert(not frames[slot]:info().valid)
    end
    local deadline = ipc.deadline(3000)
    for slot = 1, 2 do
        local ready = assert(ipc.wait({"inbox", peer.watch}, deadline))
        if ready[peer.watch] == "terminal" then
            local result = assert(peer.watch:result())
            error(result.error and result.error.message or "receiver exited early")
        end
        assert(ready.inbox, "frame return timed out")
        frames[slot] = assert(image.receive_frame())
        assert(frames[slot]:info().bytes == frame_bytes)
        if probe then assert(probe.identify(frames[slot]) == slot) end
    end
    returned = returned + 2
    local remaining = started + (returned // 2) * batch_ms - system.millis()
    if remaining > 0 then assert(not ipc.wait({"cancel"}, remaining).cancel, "cancelled") end
end
local elapsed = system.millis() - started
assert(ipc.request_cancel(peer.job_id))
local peer_result = terminal(peer.watch)
assert(peer_result.received == returned)
for _, frame in ipairs(frames) do
    frame:release()
    assert(not frame:info().valid)
end
local fps = returned * 1000.0 / elapsed
assert(fps >= 10, "JPEG relay dropped below 10 fps")
return {width=640, height=480, frame_bytes=frame_bytes, pool_frames=2,
    offered_fps=offered_fps, roundtrips=returned, elapsed_ms=elapsed, fps=fps,
    address_checks=probe and returned * 2 or 0, receiver_peak=peer_result.peak_queued,
    producer_peak=ipc.self():stats().peak_queued}
