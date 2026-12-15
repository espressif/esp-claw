local bridge = ...
local json
local function failure(code, message) return nil, {code=code,message=message or code} end
local function call(method, args, pcm)
    json = json or require("json")
    local result = json.decode(bridge(method, json.encode(args or {}), pcm))
    if result.error then
        local err = type(result.error) == "table" and result.error or {code="io_error",message=tostring(result.error)}
        if err.code == "invalid_argument" then error(err.message, 3) end
        return nil, err
    end
    return result.value
end
local function options(opts) assert(opts == nil or type(opts) == "table", "options must be a table"); return opts or {} end
local function number(value, default, minimum, maximum, integer)
    value = value == nil and default or value
    assert(type(value) == "number" and value == value and value >= minimum and value <= maximum and (not integer or value%1 == 0), "invalid audio argument")
    if integer then value=assert(math.tointeger(value),"invalid audio integer") end
    return value
end
local function bytes(value, count, offset, frame)
    offset = offset or 0
    frame = frame or 2
    local capacity, data
    if type(value) == "string" then capacity, data = #value, value
    else assert(type(value) == "table" and value.capacity and not value.closed, "IPC buffer required"); capacity, data = value.capacity, value.data end
    assert(type(offset) == "number" and offset%1 == 0 and offset >= 0 and offset <= capacity)
    if count == nil then
        count = capacity-offset
        if type(value) ~= "string" then count = count-count%frame end
    end
    assert(type(count) == "number" and count%1 == 0 and count >= 0 and count <= capacity-offset and count%frame == 0)
    data = data .. string.rep("\0", capacity-#data)
    return data:sub(offset+1, offset+count), count
end
local function object(close)
    local value = {closed=false}
    function value:close()
        if self.closed then return true end
        local ok, err = close()
        if ok then self.closed=true end
        return ok, err
    end
    return setmetatable(value, {__close=value.close,__gc=value.close})
end
local function live(value) assert(not value.closed, "audio object is closed") end
local function sleep(ms)
    local ipc = require("thread").ipc
    if not ipc.cancel_requested() then
        ipc.wait({}, ms)
        return
    end
    local until_ms = clock() + ms
    local _, is_main = coroutine.running()
    repeat
        if is_main then require("time").sleep_ms(1) else coroutine.yield() end
    until clock() >= until_ms
end
local function clock() return require("time").millis() end
local function unsupported() return failure("not_available", "this browser build has no software codec or analysis backend") end
local function unavailable() return failure("not_available", "microphone capture is unavailable in this simulator") end
local M, U = {}, {}
local voices=setmetatable({},{__mode="k"})
function M.info() return call("info") end
function M.set_output_volume(value) return call("setVolume", {number(value,nil,0,100,true)}) end
function M.get_output_volume() return call("getVolume") end
M.open_input, M.set_input_gain, M.get_input_gain = unavailable, unavailable, unavailable
M.decoder, M.encoder, M.stream_decoder, M.stream_encoder, M.analyzer = unsupported, unsupported, unsupported, unsupported, unsupported
local function output_options(opts)
    opts=options(opts)
    return {sample_rate=opts.sample_rate,channels=opts.channels,bits=opts.bits,gain=opts.gain}
end
function M.open_output(opts)
    local id, err = call("openOutput", {output_options(opts)})
    if not id then return nil, err end
    local out=object(function() return call("closeOutput",{id}) end)
    function out:info() live(self); return call("outputInfo",{id}) end
    function out:status() live(self); return call("outputStatus",{id}) end
    function out:set_gain(gain) live(self); return call("setGain",{id,gain}) end
    function out:stop() live(self); return call("stopOutput",{id}) end
    local function write(pcm, timeout)
        timeout=timeout==nil and -1 or number(timeout,nil,0,2147483647,true)
        local began, offset=clock(),0
        repeat
            local count, err=call("write",{id},pcm:sub(offset+1))
            if count == nil then return nil, err end
            offset=offset+count
            if offset==#pcm or timeout==0 or (timeout>0 and clock()-began>=timeout) then return offset end
            sleep(1)
        until false
    end
    function out:write(pcm,timeout) live(self); assert(type(pcm)=="string"); return write(pcm,timeout) end
    function out:write_from(buffer,count,timeout,offset)
        live(self); assert(type(buffer)=="table" and not buffer.closed,"IPC buffer required")
        local frame=self:info().bytes_per_frame
        local pcm,n=bytes(buffer,count,offset,frame)
        assert((offset or 0)%frame==0 and n%frame==0,"PCM must contain complete frames")
        return write(pcm,timeout)
    end
    function out:flush(timeout)
        live(self); timeout=number(timeout,5000,0,2147483647,true)
        local began=clock()
        while self:status().queued_bytes>0 do
            if clock()-began>=timeout then return failure("timeout") end
            sleep(1)
        end
        return true
    end
    return out
end
function U.player(opts)
    local id, err=call("createPlayer",{output_options(opts)})
    if not id then return nil, err end
    local player=object(function() return call("closePlayer",{id}) end)
    function player:play(path,opts)
        live(self); opts=options(opts)
        assert(opts.wait==nil or type(opts.wait)=="boolean","wait must be boolean")
        assert(not (opts.wait and opts.loop), "wait and loop are mutually exclusive")
        local ok, err=call("play",{id,path,{loop=opts.loop}})
        if not ok or not opts.wait then return ok,err end
        while true do
            local status=self:status()
            if status.state=="finished" then return true end
            if status.state=="error" then return failure("decode_error",status.last_error) end
            if status.state=="stopped" then return failure("invalid_state") end
            sleep(10)
        end
    end
    function player:status() live(self); return call("playerStatus",{id}) end
    function player:poll() live(self); return call("poll",{id}) end
    function player:stop() live(self); return call("stop",{id}) end
    function player:pause() live(self); return call("pause",{id}) end
    function player:resume() live(self); return call("resume",{id}) end
    function player:seek(ms) live(self); return call("seek",{id,ms}) end
    function player:set_gain(gain) live(self); return call("playerGain",{id,gain}) end
    return player
end
function M.sample_player(opts)
    opts=options(opts)
    local config={}
    for _,key in ipairs({"source_rate","sample_budget_bytes","max_voices","attack_ms","release_ms","limit_threshold","gain"}) do config[key]=opts[key] end
    local id,err=call("createSampler",{config})
    if not id then return nil,err end
    local sampler=object(function() return call("closeSampler",{id}) end)
    function sampler:load(sample,pcm,count) live(self); return call("load",{id,sample},bytes(pcm,count)) end
    function sampler:start() live(self); return call("start",{id}) end
    function sampler:trigger(sample,opts)
        live(self); opts=options(opts)
        local voice,err=call("trigger",{
            id,
            sample,
            opts.gain==nil and 1 or opts.gain,
            opts.delay_ms==nil and 0 or opts.delay_ms,
            opts.duration_ms==nil and 0 or opts.duration_ms,
            opts.rate==nil and 1 or opts.rate,
            opts.loop==nil and false or opts.loop,
        })
        if not voice then return nil,err end
        local handle={}
        voices[handle]={owner=self,id=voice}
        return handle
    end
    function sampler:stop(voice)
        live(self); local value=voices[voice]
        assert(value and value.owner==self,"voice belongs to another player")
        return call("stopVoice",{id,value.id})
    end
    function sampler:clear() live(self); return call("clear",{id}) end
    function sampler:status() live(self); return call("sampleStatus",{id}) end
    function sampler:set_gain(gain) live(self); return call("sampleGain",{id,gain}) end
    return sampler
end
M.pcm={}
local function store(buffer,data,count)
    assert(type(buffer)=="table" and not buffer.closed and count<=buffer.capacity,"IPC buffer required")
    buffer.data=data..(buffer.data or ""):sub(count+1)
    return true
end
local function sample(value) return math.modf(math.max(-32768,math.min(32767,value))) end
function M.pcm.gain(buffer,count,gain,last)
    local pcm,n=bytes(buffer,count); assert(n%2==0)
    gain=number(gain,nil,0,8); last=number(last,gain,0,8)
    local output={}
    for at=1,n,2 do
        local t=n>2 and (at-1)/(n-2) or 1
        output[#output+1]=string.pack("<i2",sample(string.unpack("<i2",pcm,at)*(gain+(last-gain)*t)))
    end
    return store(buffer,table.concat(output),n)
end
function M.pcm.mix(buffer,source,count,gain)
    local src,n=bytes(source,count); local dst=bytes(buffer,n); assert(n%2==0)
    gain=number(gain,1,0,8)
    local output={}
    for at=1,n,2 do output[#output+1]=string.pack("<i2",sample(string.unpack("<i2",dst,at)+string.unpack("<i2",src,at)*gain)) end
    return store(buffer,table.concat(output),n)
end
function M.pcm.tone(buffer,count,opts)
    opts=options(opts)
    assert(opts.bits==nil or opts.bits==16,"tone requires 16-bit PCM")
    local rate=number(opts.sample_rate,16000,8000,192000,true)
    local channels=number(opts.channels,1,1,2,true)
    local _,n=bytes(buffer,count,0,channels*2)
    local frequency=number(opts.freq_hz,nil,0,rate/2)
    assert(frequency>0 and frequency<rate/2 and n%(channels*2)==0)
    local gain=number(opts.gain,0.5,0,1)
    local phase=number(opts.phase,0,0,1); assert(phase<1)
    local wave=opts.wave==nil and "sine" or opts.wave
    assert(wave=="sine" or wave=="square" or wave=="triangle" or wave=="noise")
    local unsigned=math.floor(phase*4294967296)
    local state=assert(math.tointeger(unsigned-(phase>=0.5 and 4294967296 or 0)))
    local output={}
    for _=1,n//(channels*2) do
        local value
        if wave=="noise" then state=(state*1664525+1013904223)&0xffffffff; value=state/2147483648+(state<0 and 1 or -1)
        elseif wave=="sine" then value=math.sin(phase*2*math.pi)
        elseif wave=="square" then value=phase<0.5 and 1 or -1
        else value=1-4*math.abs(phase-0.5) end
        local packed=string.pack("<i2",sample(value*gain*32767))
        output[#output+1]=string.rep(packed,channels)
        phase=(phase+frequency/rate)%1
    end
    store(buffer,table.concat(output),n)
    return (wave=="noise" and state/4294967296+(state<0 and 1 or 0) or phase)%1
end
U.measure,U.record=unavailable,unavailable
U.decode=unsupported
function U.play_tone(frequency,duration,opts)
    opts=options(opts); duration=number(duration,nil,1,3600000,true)
    assert(opts.bits==nil or opts.bits==16,"tone requires 16-bit PCM")
    local gain=number(opts.gain,0.5,0,1)
    local wave=opts.wave==nil and "sine" or opts.wave
    assert(wave=="sine" or wave=="square" or wave=="triangle" or wave=="noise")
    local rate=number(opts.sample_rate,16000,8000,192000,true); local channels=number(opts.channels,1,1,2,true)
    frequency=number(frequency,nil,0,rate/2); assert(frequency>0 and frequency<rate/2)
    local frame=channels*2; local block=rate//50
    local buffer <close> = require("thread").ipc.buffer(block*frame)
    local opened,err=M.open_output({sample_rate=rate,channels=channels,bits=16})
    if not opened then return nil,err end
    local output <close> = opened
    local frames=duration//1000*rate+duration%1000*rate//1000; local phase=0
    while frames>0 do
        local count=math.min(frames,block)*frame
        phase=M.pcm.tone(buffer,count,{sample_rate=rate,channels=channels,freq_hz=frequency,gain=gain,wave=wave,phase=phase})
        local wrote,err=output:write_from(buffer,count)
        if not wrote then return nil,err end
        frames=frames-count//frame
    end
    return output:flush()
end
M.utils=U
return M
