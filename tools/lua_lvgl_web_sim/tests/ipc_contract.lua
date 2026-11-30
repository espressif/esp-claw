-- Run from the repository root with Lua 5.4 or later.
local browser = package.loaded.thread and package.loaded.thread.ipc
local self = browser and "/uploads/scripts/ipc_contract.lua" or "tools/lua_lvgl_web_sim/tests/ipc_contract.lua"
if args and args.child then
    local ipc=require("thread").ipc
    for i=1,10 do assert(ipc.report_progress(i)) end
    local ready=assert(ipc.wait({"inbox","stream","cancel"}))
    assert(ready.inbox and ready.stream and ready.cancel)
    local rx,buf=ipc.self(),ipc.buffer(4)
    assert(rx:recv_into(buf)==3 and ipc.bytes(buf,3)=="a\0b")
    assert(rx:read_into(buf)==3 and ipc.bytes(buf,3)=="xyz")
    assert(rx:stats().dropped_bytes==1)
    return 17
end
local thread=package.loaded.thread
if not browser then
    local now=0
    thread={_clock_ms=function() return now end,_lvgl_ready=function() return true end,
        start=function() return "legacy" end,get=function() return nil end}
    package.loaded.thread=thread
    package.loaded.delay={delay_ms=function(ms) now=now+ms end}
    dofile("tools/lua_lvgl_web_sim/sim_assets/ipc.lua")
    assert(thread.start("old_job")== "legacy")
end
local ipc=thread.ipc
local job=assert(thread.start(self,{child=true},{watch=true,inbox={depth=1,item_size=4},stream_bytes=3}))
-- First wait runs the child until it publishes progress and blocks.
local w=job.watch
assert(ipc.wait({w},100)[w]=="progress")
local value,seq=w:progress()
assert(value==10 and seq==10)
local tx=assert(ipc.open(job.job_id))
assert(tx:send("a\0b"))
local _,err=tx:send("z")
assert(err.code=="full")
local writer=assert(ipc.stream_writer(job.job_id))
assert(writer:write("xyzw")==3)
assert(ipc.request_cancel(job.job_id))
assert(ipc.wait({w},ipc.deadline(100))[w]=="terminal")
local ready=ipc.wait({"lvgl",w},0)
assert(ready[w]=="terminal" and (browser or ready.lvgl))
assert(w:result().value==17)
assert(select(2,tx:send("again")).code=="closed")
assert(not next(ipc.wait({},0)))
local stopped=assert(thread.start(self,{child=true},{name="another",inbox=true,watch=true}))
assert(select(2,ipc.open("another")).code=="not_found")
assert(thread.stop(stopped.job_id).status=="stopping")
assert(ipc.wait({stopped.watch},100)[stopped.watch]=="terminal")
assert(stopped.watch:result().status=="stopped")
print("simulator IPC contract passed")
