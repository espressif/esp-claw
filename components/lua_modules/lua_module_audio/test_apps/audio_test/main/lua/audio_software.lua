-- Requiring software modules must not initialize hardware, tasks or another Lua VM.
local test = require("audio_test")
local before = test.stats()
local utils = require("audio").utils
local audio = require("audio")
assert(require("audio") == audio and require("audio").utils == utils)
assert(not pcall(require, "audio_utils"))
assert(audio.player == nil and type(utils.player) == "function")
local ipc = require("thread").ipc
local pcm <close> = assert(ipc.buffer(640))
assert(audio.pcm.tone(pcm, 640, {sample_rate = 16000, freq_hz = 1000}) >= 0)
local analyzer <close> = assert(audio.analyzer({sample_rate = 16000, fft_size = 0, hop_size = 320}))
assert(analyzer:push(pcm, 640).rms > 0)
local info = audio.info()
assert(info.capabilities.pcm and info.capabilities.analyzer and info.capabilities.decoder)
if not info.capabilities.output then
    assert(info.tracks.total == 0)
    for _, operation in ipairs({audio.open_output, audio.get_output_volume, function() return audio.set_output_volume(50) end, utils.player, audio.sample_player, function() return utils.play_tone(1000, 20) end}) do
        local value, err = operation()
        assert(value == nil and err.code == "not_available")
    end
end
if not info.capabilities.input then
    assert(info.inputs.total == 0)
    for _, operation in ipairs({audio.open_input, audio.get_input_gain, function() return audio.set_input_gain(20) end, function() return utils.measure(40) end}) do
        local value, err = operation()
        assert(value == nil and err.code == "not_available")
    end
    local storage = require("storage")
    local path = storage.join_path(storage.get_root_dir(), "unavailable-record.wav")
    do
        local file <close> = assert(io.open(path, "wb"))
        assert(file:write("preserved"))
    end
    local value, err = utils.record(path, 20, {sample_rate=16000})
    assert(value == nil and err.code == "not_available")
    do
        local file <close> = assert(io.open(path, "rb"))
        assert(file:read("*a") == "preserved")
    end
end
assert(audio.info().decoders.free == info.decoders.free)
assert(test.stats().tasks == before.tasks)
if args and args.allocations then
    local storage = require("storage")
    local path = storage.join_path(storage.get_root_dir(), "allocation.wav")
    local format = {sample_rate=16000,channels=1,bits=16}
    local function file_encoder()
        local encoder,err=audio.encoder({path=path,sample_rate=16000})
        if not encoder then return nil,err end
        local owned <close> = encoder
        local written,write_err=encoder:write(pcm)
        if not written then return nil,write_err end
        return encoder:finish()
    end
    assert(file_encoder())
    local cases={
        {"analyzer",function() local value <close>,err=audio.analyzer({sample_rate=16000,fft_size=512,bands=16});if not value then return nil,err end;value:push(pcm);return value:push(pcm) end},
        {"file_encoder",file_encoder},
        {"decoder",function() local value <close>,err=audio.decoder(path,format);return value~=nil,err end},
        {"decode",function() local value <close>,bytes=utils.decode(path,format);return value~=nil,bytes end},
    }
    if #info.capabilities.stream_encoder_formats>0 then
        local kind=info.capabilities.stream_encoder_formats[1]
        cases[#cases+1]={"stream_encoder",function()
            local value <close>,err=audio.stream_encoder({format=kind,sample_rate=16000})
            if not value then return nil,err end
            local packets,encode_err=value:encode(pcm)
            if not packets then return nil,encode_err end
            return value:finish()
        end}
    end
    for _,kind in ipairs(info.capabilities.stream_decoder_formats) do
        if kind=="pcm" then
            cases[#cases+1]={"stream_decoder",function()
                local value <close>,err=audio.stream_decoder({format="pcm",src_sample_rate=16000,src_channels=1,sample_rate=16000})
                return value~=nil,err
            end}
            break
        end
    end
    if info.capabilities.output then
        cases[#cases+1]={"output",function() local value <close>,err=audio.open_output(format);return value~=nil,err end}
        cases[#cases+1]={"player",function() local value <close>,err=utils.player(format);return value~=nil,err end}
        cases[#cases+1]={"sample_player",function()
            local value <close>,err=audio.sample_player({source_rate=16000})
            if not value then return nil,err end
            return value:load(1,pcm)
        end}
        cases[#cases+1]={"play_tone",function()return utils.play_tone(440,20,format)end}
    end
    if info.capabilities.input then
        cases[#cases+1]={"input",function()local value <close>,err=audio.open_input(format);return value~=nil,err end}
        cases[#cases+1]={"measure",function()return utils.measure(40,{sample_rate=16000,fft_size=512,bands=16})end}
        cases[#cases+1]={"record",function()return utils.record(path,20,format)end}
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
