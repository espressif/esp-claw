-- The browser runs opted-in IPC workers cooperatively on its Asyncify thread.
local thread, time = require("thread"), require("time")
local clock, legacy_start, legacy_get = thread._clock_ms, thread.start, thread.get
local ipc, jobs, next_id = {}, {}, 0
local function failure(code) return nil, {code=code, message=code} end
local function copy(value)
    if type(value) ~= "table" then return value end
    local out = {}
    for key, item in pairs(value) do out[key] = copy(item) end
    return out
end
local function endpoint(id, options)
    local inbox = options.inbox == true and {} or options.inbox or {}
    if options.inbox then
        assert(math.type(inbox.depth or 8) == "integer" and (inbox.depth or 8) >= 1 and (inbox.depth or 8) <= 32)
        assert(math.type(inbox.item_size or 256) == "integer" and (inbox.item_size or 256) >= 1 and (inbox.item_size or 256) <= 4096)
    end
    assert(math.type(options.stream_bytes or 0) == "integer" and (options.stream_bytes or 0) >= 0 and (options.stream_bytes or 0) <= 65536)
    return {id=id, name=options.name, exclusive=options.exclusive, queue={}, depth=options.inbox and (inbox.depth or 8) or 0,
        size=inbox.item_size or 256, ring="", capacity=options.stream_bytes or 0,
        dropped=0, peak=0, sequence=0, status="running"}
end
local root = endpoint("sim0001", {})
local current = root
local function find(id)
    if id == root.id then return root end
    for i = #jobs, 1, -1 do
        local job = jobs[i]
        if job.id == id or job.name == id then return job end
    end
end
local function finish(job, status, value, err)
    job.status, job.value, job.error, job.terminal = status, value, err, true
    job.queue, job.ring, job.co = {}, "", nil
end
local function tick()
    for _, job in ipairs(jobs) do
        if job.hard_stop and not job.terminal then
            coroutine.close(job.co)
            finish(job, "stopped")
        elseif not job.terminal then
            current = job
            local ok, value, err = coroutine.resume(job.co)
            current = root
            if not ok then finish(job, "failed", nil, {code="script_error", message=tostring(value)})
            elseif coroutine.status(job.co) == "dead" then
                finish(job, value == nil and err and "failed" or "done", value, err)
            elseif job.until_ms and clock() >= job.until_ms then finish(job, "timeout") end
        end
    end
end
local function snapshot(j)
    return {job_id=j.id, status=j.status, value=copy(j.value), error=copy(j.error)}
end
local function watch(j)
    local w = {job=j, sequence=0}
    j.watched = true
    function w:close() j.watched, self.job = false, nil; return true end
    function w:progress()
        if not self.job then return failure("closed") end
        if j.sequence == 0 then return failure("empty") end
        self.sequence = j.sequence
        return copy(j.progress), self.sequence
    end
    function w:result()
        if not self.job then return failure("closed") end
        if not j.terminal then return failure("pending") end
        self:close()
        return snapshot(j)
    end
    return setmetatable(w, {__close=w.close,__gc=w.close})
end
function thread.start(path, args, opts)
    opts = opts or {}
    if not (opts.inbox or opts.watch or opts.stream_bytes) then return legacy_start(path,args,opts) end
    local active = 1
    for i = #jobs, 1, -1 do
        local j = jobs[i]
        if not j.terminal then
            active = active + 1
            if (opts.name and j.name == opts.name) or (opts.exclusive and j.exclusive == opts.exclusive) then
                if opts.replace then thread.stop(j.id) end
                return failure("busy")
            end
        end
    end
    if active >= 4 then return failure("busy") end
    if #jobs >= 16 then
        for i,j in ipairs(jobs) do if j.terminal and not j.watched then table.remove(jobs,i); break end end
        if #jobs >= 16 then return failure("busy") end
    end
    next_id = next_id + 1
    local j = endpoint(string.format("%016x",next_id),opts)
    j.parent = current
    local env = setmetatable({args=copy(args)}, {__index=_G})
    env._G = env
    env.require = function(name)
        if name == "runtime" then return {context=function() return {job_id=j.id,script_path=path} end} end
        if name == "time" then return setmetatable({sleep_ms=function(ms) ipc.wait({},ms) end}, {__index=time}) end
        return require(name)
    end
    local child, err = loadfile(path,"t",env)
    if not child then return nil, {code="load_failed",message=err} end
    j.co = coroutine.create(child)
    if opts.timeout_ms and opts.timeout_ms > 0 then j.until_ms = clock()+opts.timeout_ms end
    jobs[#jobs+1] = j
    return {job_id=j.id,status="accepted",watch=opts.watch and watch(j) or nil}
end
function thread.get(id) local j=find(id); if j then return snapshot(j) end; return legacy_get(id) end
function thread.stop(id)
    local target=find(id)
    if not target then return failure("not_found") end
    for _,j in ipairs(jobs) do
        local ancestor=j
        while ancestor do
            if target==ancestor then
                if not j.terminal then j.hard_stop,j.status=true,"stopping" end
                break
            end
            ancestor=ancestor.parent
        end
    end
    return snapshot(target)
end
function ipc.deadline(ms) return {until_ms=clock()+ms} end
function ipc.report_progress(value)
    current.progress, current.sequence = copy(value), current.sequence+1
    return true
end
function ipc.request_cancel(id)
    local j=find(id)
    if not j or j.id~=id then return failure("not_found") end
    if j.terminal then return failure("closed") end
    j.cancel = true
    return true
end
function ipc.cancel_requested() return current.cancel or false end
function ipc.wait(sources, timeout)
    local until_ms = type(timeout) == "table" and timeout.until_ms or
        (timeout and timeout >= 0 and clock()+timeout or math.huge)
    while true do
        local ready = {}
        if current.cancel then ready.cancel=true end
        for _,s in ipairs(sources) do
            if s=="lvgl" and current==root and thread._lvgl_ready() then ready.lvgl=true
            elseif s=="inbox" and #current.queue>0 then ready.inbox=true
            elseif s=="stream" and #current.ring>0 then ready.stream=true
            elseif type(s)=="table" then
                if not s.job then ready[s]="closed"
                elseif s.job.terminal then ready[s]="terminal"
                elseif s.job.sequence ~= s.sequence then ready[s]="progress" end
            end
        end
        if next(ready) or clock()>=until_ms then return ready end
        if current==root then tick(); time.sleep_ms(1) else coroutine.yield() end
    end
end
function ipc.buffer(size)
    assert(math.type(size)=="integer" and size>0)
    local buffer={capacity=size,data="",closed=false}
    function buffer:close() self.capacity,self.data,self.closed=0,"",true; return true end
    return setmetatable(buffer,{__close=buffer.close,__gc=buffer.close})
end
function ipc.bytes(buf,n) return buf.data:sub(1,n or #buf.data) end
local function bytes(v,n) return type(v)=="string" and v or ipc.bytes(v,n) end
function ipc.open(id)
    local j=find(id)
    if not j or j.id~=id then return failure("not_found") end
    local handle = {}
    function handle:send(value,n)
        if self.closed or j.terminal then return failure("closed") end
        if j.depth==0 then return failure("unavailable") end
        local data=bytes(value,n)
        if #data>j.size then return failure("too_large") end
        if #j.queue>=j.depth then return failure("full") end
        j.queue[#j.queue+1]=data
        j.peak=math.max(j.peak,#j.queue)
        return true
    end
    function handle:close() self.closed=true; return true end
    return setmetatable(handle,{__close=handle.close,__gc=handle.close})
end
function ipc.self()
    local j,rx=current,{}
    function rx:recv()
        if self.closed then return failure("closed") end
        if #j.queue==0 then return failure("empty") end
        return table.remove(j.queue,1)
    end
    function rx:recv_into(buf)
        if j.queue[1] and #j.queue[1]>buf.capacity then return failure("too_large") end
        local s,err=self:recv()
        if not s then return nil,err end
        buf.data=s
        return #s
    end
    function rx:read_into(buf,n)
        if self.closed then return failure("closed") end
        if j.capacity==0 then return failure("unavailable") end
        if #j.ring==0 then return 0 end
        local count=math.min(n or buf.capacity,buf.capacity,#j.ring)
        buf.data,j.ring=j.ring:sub(1,count),j.ring:sub(count+1)
        return count
    end
    function rx:stats()
        return {queued=#j.queue,peak_queued=j.peak,available=#j.ring,capacity=j.capacity,dropped_bytes=j.dropped}
    end
    function rx:close() self.closed=true; return true end
    return setmetatable(rx,{__close=rx.close,__gc=rx.close})
end
function ipc.stream_writer(id)
    local j=find(id)
    if not j or j.id~=id then return failure("not_found") end
    if j.terminal then return failure("closed") end
    if j.writer then return failure("busy") end
    if j.capacity==0 then return failure("unavailable") end
    local w={}
    j.writer=true
    function w:write(value,n)
        if self.closed or j.terminal then return failure("closed") end
        local data=bytes(value,n)
        local count=math.min(j.capacity-#j.ring,#data)
        j.ring,j.dropped=j.ring..data:sub(1,count),j.dropped+#data-count
        return count
    end
    function w:close()
        if not self.closed then j.writer=false; self.closed=true end
        return true
    end
    return setmetatable(w,{__close=w.close,__gc=w.close})
end
thread.ipc=ipc
