-- Zero-copy cross-VM camera streaming pipeline using thread.ipc and wait.any.
-- Must be started from a script file so the producer can spawn this script as a worker.
--
-- Optional args (table):
--   path       (string) V4L2 device path (defaults to the first listed camera)
--   frames     (number) total frames to transfer (default: 5)
--   width      (number) requested width (default: 640)
--   height     (number) requested height (default: 480)
--   format     (table)  preferred pixel formats (optional)
--   policy     (string) capture queue policy: "latest" or "fifo" (default: "latest")
--   timeout_ms (number) per-wait timeout in milliseconds (default: 3000)

local camera = require("camera")
local image = require("image")
local runtime = require("runtime")
local thread = require("thread")
local wait = require("wait")

local ipc = thread.ipc
local opts = type(args) == "table" and args or {}

local function format_err(err)
    if type(err) == "table" then
        return string.format("%s (%s)", tostring(err.message or "unknown"), tostring(err.code or "error"))
    end
    return tostring(err)
end

if opts.consumer then
    local processed = 0
    while true do
        local ready, wait_err = ipc.wait({ "inbox", "cancel" })
        if not ready then
            error("consumer ipc.wait failed: " .. format_err(wait_err))
        end
        if ready.inbox then
            local frame <close>, recv_err = image.receive_frame()
            if not frame then
                error("image.receive_frame failed: " .. format_err(recv_err))
            end
            local info = frame:info()
            if not info.valid or info.bytes == 0 then
                error("received invalid frame")
            end
            processed = processed + 1
            local ok, prog_err = ipc.report_progress(processed)
            if not ok then
                error("ipc.report_progress failed: " .. format_err(prog_err))
            end
        elseif ready.cancel then
            return processed
        end
    end
end

local script = assert(runtime.context().script_path, "run as a file job so the worker can load this script")
local devices = camera.list_devices()
if #devices == 0 then
    error("no camera device available")
end

local path = opts.path or devices[1].path
local target_frames = opts.frames or 5
local timeout_ms = opts.timeout_ms or 3000
local open_opts = {
    width = opts.width or 640,
    height = opts.height or 480,
    format = opts.format,
    nearest = true,
    buffers = 2,
    policy = opts.policy or "latest",
    settle = 0,
}

local cam <close>, open_err = camera.open(path, open_opts)
if not cam then
    error("camera.open failed for " .. tostring(path) .. ": " .. format_err(open_err))
end

local worker, start_err = thread.start(script, { consumer = true }, {
    inbox = { depth = 2, item_size = 8 },
    watch = true,
    timeout_ms = 0,
})
if not worker then
    error("thread.start failed: " .. format_err(start_err))
end

-- Ensure an unexpected error in the producer still terminates the background worker.
local worker_guard <close> = setmetatable({}, {
    __close = function()
        if worker and worker.job_id then
            pcall(thread.stop, worker.job_id)
        end
    end,
})

local tx, open_tx_err = ipc.open(worker.job_id)
if not tx then
    error("ipc.open failed: " .. format_err(open_tx_err))
end
local watch = worker.watch

local sent = 0
local processed = 0
while sent < target_frames do
    -- Backpressure: keep at most two borrowed camera buffers in flight.
    if sent - processed >= 2 then
        local ready, wait_err = ipc.wait({ watch }, timeout_ms)
        if not ready or ready[watch] ~= "progress" then
            error("worker backpressure wait failed: " .. format_err(wait_err or (ready and ready[watch])))
        end
        processed = assert(watch:progress())
    else
        local ready, wait_err = wait.any({ cam }, timeout_ms)
        if not ready then
            error("wait.any failed: " .. format_err(wait_err))
        end
        local frame, read_err = cam:try_read()
        if frame then
            local ok, send_err = frame:send(tx)
            if not ok then
                frame:release()
                error("frame:send failed: " .. format_err(send_err))
            end
            sent = sent + 1
        elseif read_err then
            error("cam:try_read failed: " .. format_err(read_err))
        end
    end
end

local stats = cam:stats()
cam:close()

local cancel_ok, cancel_err = ipc.request_cancel(worker.job_id)
if not cancel_ok then
    error("ipc.request_cancel failed: " .. format_err(cancel_err))
end

while true do
    local ready, wait_err = ipc.wait({ watch }, timeout_ms)
    if not ready then
        error("worker shutdown wait failed: " .. format_err(wait_err))
    end
    local ev = ready[watch]
    if ev == "progress" then
        processed = assert(watch:progress())
    elseif ev == "terminal" then
        break
    else
        error("unexpected watch event: " .. tostring(ev))
    end
end

local result = assert(watch:result())
worker = nil
if result.status ~= "done" then
    error("consumer finished with status " .. tostring(result.status))
end

return {
    path = path,
    sent = sent,
    processed = result.value,
    stats = stats,
}
