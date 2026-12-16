-- Requiring software modules must not initialize hardware, tasks or another Lua VM.
local test = require("audio_test")
local before = test.stats()
local audio = require("audio")
assert(require("audio") == audio)
assert(audio.utils == nil and audio.analyzer == nil)
assert(type(audio.player) == "function" and type(audio.sampler) == "function")
assert(type(audio.meter) == "function" and type(audio.spectrum) == "function")
local ipc = require("thread").ipc
local pcm <close> = assert(ipc.buffer(640))
assert(audio.pcm.tone(pcm, 640, {sample_rate = 16000, freq_hz = 1000}) >= 0)
local meter <close> = assert(audio.meter({sample_rate = 16000, window_size = 320}))
assert(meter:push(pcm, 640).rms > 0)
local info = audio.info()
assert(info.capabilities.pcm and info.capabilities.converter and info.capabilities.meter and info.capabilities.spectrum and info.capabilities.analyzer == nil and info.capabilities.reader and info.capabilities.writer)
if not info.capabilities.output then
    assert(info.tracks.total == 0)
    for _, operation in ipairs({
        audio.open_output, audio.output_volume, function() return audio.output_volume(50) end,
        audio.output_mute, function() return audio.output_mute(true) end, audio.player, audio.sampler,
    }) do
        local value, err = operation()
        assert(value == nil and err.code == "not_available")
    end
end
if not info.capabilities.input then
    assert(info.inputs.total == 0)
    for _, operation in ipairs({
        audio.open_input, audio.input_gain, function() return audio.input_gain(20) end,
        audio.input_mute, function() return audio.input_mute(true) end,
    }) do
        local value, err = operation()
        assert(value == nil and err.code == "not_available")
    end
end
assert(audio.info().decoders.free == info.decoders.free)
assert(test.stats().tasks == before.tasks)
if args and args.allocations then
    local storage = require("storage")
    local path = storage.join_path(storage.get_root_dir(), "allocation.wav")
    local format = {sample_rate=16000,channels=1,bits=16}
    local function writer_roundtrip()
        local writer,err=audio.writer(path,{input=format})
        if not writer then return nil,err end
        local owned <close> = writer
        local written,write_err=writer:write(pcm)
        if not written then return nil,write_err end
        return writer:finish()
    end
    assert(writer_roundtrip())
    local cases={
        {"meter",function() local value <close>,err=audio.meter({sample_rate=16000,window_size=320});if not value then return nil,err end;return value:push(pcm) end},
        {"spectrum",function() local value <close>,err=audio.spectrum({sample_rate=16000,fft_size=512,bands=16});if not value then return nil,err end;assert(#value:info().band_edges_hz==17);value:push(pcm);return value:push(pcm) end},
        {"converter",function() local value <close>,err=audio.converter({input={sample_rate=16000},output={sample_rate=48000,channels=2}});if not value then return nil,err end;local out <close>,buf_err=ipc.buffer(2048);if not out then return nil,buf_err end;return value:convert_into(pcm,out) end},
        {"writer",writer_roundtrip},
        {"reader",function() local value <close>,err=audio.reader(path,format);return value~=nil,err end},
        {"read_all",function() local r <close>,err=audio.reader(path,format);if not r then return nil,err end;local value <close>,bytes=r:read_all();return value~=nil,bytes end},
    }
    if #info.capabilities.encoder_formats>0 then
        local kind=info.capabilities.encoder_formats[1]
        cases[#cases+1]={"encoder",function()
            local value <close>,err=audio.encoder({format=kind,input={sample_rate=16000}})
            if not value then return nil,err end
            local packets,encode_err=value:encode(pcm)
            if not packets then return nil,encode_err end
            return value:finish()
        end}
    end
    for _,kind in ipairs(info.capabilities.decoder_formats) do
        if kind=="pcm" then
            cases[#cases+1]={"decoder",function()
                local value <close>,err=audio.decoder({format="pcm",input={sample_rate=16000,channels=1},output={sample_rate=16000}})
                return value~=nil,err
            end}
            break
        end
    end
    if info.capabilities.output then
        cases[#cases+1]={"output",function() local value <close>,err=audio.open_output(format);return value~=nil,err end}
        cases[#cases+1]={"player",function() local value <close>,err=audio.player(format);return value~=nil,err end}
        cases[#cases+1]={"sampler",function()
            local value <close>,err=audio.sampler({sample_rate=16000})
            if not value then return nil,err end
            return value:load(1,pcm)
        end}
    end
    if info.capabilities.input then
        cases[#cases+1]={"input",function()local value <close>,err=audio.open_input(format);return value~=nil,err end}
    end
    for _,case in ipairs(cases) do
        assert(case[2](),"warm creation failed: "..case[1])
        collectgarbage("collect")
        for _,fault in ipairs({{"native",test.allocation_call},{"lua",test.lua_allocation_call}}) do
            local finished=false
            for nth=1,128 do
                local injected,ok,result=fault[2](nth,case[2])
                collectgarbage("collect")
                local after=audio.info()
                local label=fault[1]..":"..case[1]..":"..nth
                assert(after.tracks.free==info.tracks.free and after.inputs.free==info.inputs.free and after.decoders.free==info.decoders.free,"allocation failure retained resources: "..label)
                if not injected then assert(ok and result,"healthy creation failed: "..label);finished=true;break end
            end
            assert(finished,"allocation traversal exceeded its bound: "..fault[1]..":"..case[1])
        end
    end
    assert(os.remove(path))
    return {allocation_complete=true}
end
return {software_complete = true}
