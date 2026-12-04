-- Pass this script's path as args.script; receivers are started from the same file.
local thread, image, probe = require("thread"), require("image"), require("frame_probe")
local ipc, script = thread.ipc, args and args.script
if args and args.receiver then
    assert(ipc.report_progress("ready"))
    assert(ipc.wait({"cancel"}).cancel)
    if args.consume then
        local frame <close> = assert(image.receive_frame())
        probe.check(frame)
        assert(probe.identify(frame) == 1)
        assert(frame:info().valid)
    end
    return true
end
for _,consume in ipairs({true,false}) do
    local before=probe.returns()
    local j=assert(thread.start(script,{receiver=true,consume=consume},{inbox={depth=1,item_size=4},watch=true}))
    local w=j.watch
    assert(ipc.wait({w},1000)[w]=="progress")
    w:progress()
    local tx=assert(ipc.open(j.job_id))
    local frame=probe.new()
    probe.remember(frame, 1)
    local view=image.convert(frame,image.GRAY8)
    local _,shared=frame:send(tx)
    assert(shared.code=="shared")
    view:release()
    assert(frame:send(tx) and not frame:info().valid)
    local other=probe.new()
    local _,full=other:send(tx)
    assert(full.code=="full")
    probe.check(other)
    other:release()
    assert(ipc.request_cancel(j.job_id))
    assert(ipc.wait({w},1000)[w]=="terminal" and w:result().status=="done")
    assert(probe.returns()==before+2)
end
return true
