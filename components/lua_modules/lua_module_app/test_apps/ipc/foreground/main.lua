local thread, app = require("thread"), require("app")
local ipc = thread.ipc
local opts = args or {}
if opts.hold then ipc.wait({"cancel"}); return end
if opts.consume_without_reply then
    assert(ipc.wait({"inbox"},3000).inbox)
    assert(app.receive_command())
    return
end
local commands, slowest, worker = {}, {}, nil
local touches, ui_peak_kib, worker_peak_kib = 0, 0, 0
local tail_size = ((opts.seconds or 600) * 10) // 100 + 1
local function record_touch(event)
    touches = touches + 1
    if touches % 100 == 0 then ui_peak_kib = math.max(ui_peak_kib, collectgarbage("count")) end
    -- For N clicks the nearest-rank P99 is the (N // 100 + 1)th largest delay.
    local latency = event.queue_latency_us
    if #slowest == tail_size and latency <= slowest[tail_size] then return end
    local at = math.min(#slowest + 1, tail_size)
    while at > 1 and slowest[at - 1] < latency do
        slowest[at] = slowest[at - 1]
        at = at - 1
    end
    slowest[at] = latency
end
if opts.ui then
    local lvgl = require("lvgl")
    lvgl.init()
    local screen = lvgl.create_screen()
    local button = lvgl.button(screen, {w=80,h=80})
    button:on("clicked", record_touch)
    screen:load()
    local target
    for _, node in ipairs(assert(lvgl.inspect()).nodes) do
        if node.type == "button" then target = node.target end
    end
    local dir = assert(require("runtime").context().script_path:match("^(.*)/"))
    worker = assert(thread.start(dir .. "/progress.lua", {target=assert(target), seconds=opts.seconds or 600},
        {watch=true, timeout_ms=0})).watch
end
local progress = 0
local sources = {"inbox", "lvgl", worker}
while worker or not (commands.peer and commands.router) do
    local ready = assert(ipc.wait(sources, opts.ui and 10000 or 3000))
    assert(next(ready), "command/interaction timeout")
    if ready.lvgl then require("lvgl").process_events(0, 8) end
    if ready.inbox then
        local command = assert(app.receive_command())
        assert(command.command == "ping")
        local origin = command.payload.origin
        assert(app.reply(command.command_id, origin))
        commands[origin] = true
    end
    if worker and ready[worker] == "progress" then
        progress = assert(worker:progress())
    elseif worker and ready[worker] == "terminal" then
        local result = assert(worker:result())
        assert(result.status == "done", require("json").encode(result))
        progress, worker_peak_kib = result.value.updates, result.value.sampled_peak_kib
        sources[3], worker = nil, nil
    end
end
if opts.ui then
    require("lvgl").process_events(0, 8)
    require("lvgl").deinit()
end
assert(touches <= progress // 10, "more clicks than the injector sent")
return {peer=commands.peer, router=commands.router, progress=progress, touches=touches,
        expected_touches=progress // 10, all_delivered=(touches == progress // 10),
        touch_p99_us=slowest[touches // 100 + 1] or 0, retained_latency_samples=#slowest,
        ui_sampled_peak_kib=ui_peak_kib, worker_sampled_peak_kib=worker_peak_kib}
