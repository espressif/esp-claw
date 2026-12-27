/* Web Audio playback uses the same Lua-facing ownership rules as the device. */
function createSimAudio(getModule, log = () => {}) {
  const outputs = new Map(), players = new Map(), samplers = new Map();
  const trackLimit = 3, mediaLimit = 2;
  let nextId = 1, context, volume = 70, muted = false;
  const finite = (value, min, max, integer = false) => {
    if (!Number.isFinite(value) || value < min || value > max || (integer && !Number.isInteger(value))) throw Object.assign(Error('invalid audio argument'), {code:'invalid_argument'});
    return value;
  };
  const get = (map, id) => { const value = map.get(id); if (!value) throw Error('audio object closed'); return value; };
  const ctx = () => context ||= new (globalThis.AudioContext || globalThis.webkitAudioContext)();
  const unlock = () => { try { ctx().resume()?.catch(error => log(error.message)); } catch (error) { log(error.message); } };
  function output(id) { return get(outputs, id); }
  function parseFormat(opts = {}) {
    if(!opts || typeof opts!=='object' || Array.isArray(opts)) throw Object.assign(Error('audio options must be an object'),{code:'invalid_argument'});
    return {sample_rate:finite(opts.sample_rate ?? 16000,8000,192000,true), channels:finite(opts.channels ?? 1,1,2,true), bits:finite(opts.bits ?? 16,16,32,true)};
  }
  function createOutput(opts = {}) {
    const format = parseFormat(opts), level = finite(opts.gain ?? 1,0,2);
    if (![16,32].includes(format.bits)) throw Object.assign(Error('invalid PCM depth'),{code:'invalid_argument'});
    if (outputs.size >= trackLimit) throw Object.assign(Error('audio tracks full'),{code:'busy'});
    const id = nextId++, gain = ctx().createGain();
    gain.gain.value = muted ? 0 : level * volume / 100; gain.connect(ctx().destination);
    outputs.set(id,{id,gain,level,format,nextTime:0,consumedFrames:0,sources:new Set()});
    return id;
  }
  function makeBuffer(bytes, format) {
    const frame = format.channels * format.bits / 8;
    if (!bytes || !bytes.length || bytes.length % frame) throw Object.assign(Error('PCM must contain complete frames'),{code:'invalid_argument'});
    const buffer=ctx().createBuffer(format.channels,bytes.length/frame,format.sample_rate);
    const view=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
    for(let channel=0;channel<format.channels;channel++) {
      const data=buffer.getChannelData(channel);
      for(let i=0;i<data.length;i++) {
        const offset=(i*format.channels+channel)*format.bits/8;
        data[i]=format.bits===16 ? view.getInt16(offset,true)/32768 : view.getInt32(offset,true)/2147483648;
      }
    }
    return buffer;
  }
  function stopSource(voice) {
    voice.source.onended = null;
    voice.source.stop(); voice.source.disconnect(); voice.gain?.disconnect();
  }
  function stopOutput(id) {
    const out=output(id);
    for(const source of out.sources) { source.onended=null; source.stop(); source.disconnect(); }
    out.sources.clear(); out.nextTime=0;
    return true;
  }
  function outputStatus(id) {
    const out=output(id), frame=out.format.channels*out.format.bits/8;
    const ms=Math.max(0,(out.nextTime-ctx().currentTime)*1000);
    return {queued_bytes:Math.min(Math.floor(out.format.sample_rate*0.16),Math.ceil(ms*out.format.sample_rate/1000))*frame, queued_ms:ms,
      capacity_bytes:Math.floor(out.format.sample_rate*0.16)*frame, in_flight_bytes:0, pending_input_bytes:0, pending_output_bytes:0, consumed_frames:out.consumedFrames, missing_frames:0, last_error:'ESP_OK'};
  }
  function write(id,bytes) {
    const out=output(id), format=out.format, frame=format.channels*format.bits/8;
    if(!bytes || bytes.length%frame) throw Object.assign(Error('PCM must contain complete frames'),{code:'invalid_argument'});
    const room=outputStatus(id).capacity_bytes-outputStatus(id).queued_bytes;
    const count=Math.min(bytes.length,Math.max(0,room-room%frame));
    if(!count) return 0;
    const source=ctx().createBufferSource(); source.buffer=makeBuffer(bytes.subarray(0,count),format);
    source.connect(out.gain); out.sources.add(source);
    source.onended=()=>{out.sources.delete(source); source.disconnect();};
    const at=Math.max(ctx().currentTime,out.nextTime);
    source.start(at); out.nextTime=at+source.buffer.duration;
    out.consumedFrames += count / frame;
    return count;
  }
  function applyGain(out) {
    const value=muted ? 0 : out.level*volume/100;
    out.gain.gain.value=value;
  }
  function setVolume(value) {
    volume=finite(value,0,100,true);
    for(const out of outputs.values()) applyGain(out);
    return true;
  }
  function setMute(value) {
    if(typeof value!=='boolean') throw Object.assign(Error('invalid audio mute'),{code:'invalid_argument'});
    muted=value;
    for(const out of outputs.values()) applyGain(out);
    return true;
  }
  function getMute() { return muted; }
  function setGain(id,value) { const out=output(id); out.level=finite(value,0,2); applyGain(out); return true; }
  function publish(player,state,error='',positionMs) {
    player.state=state; player.error=error;
    if(!['preparing','playing'].includes(state)) player.buffering=false;
    const pos = positionMs ?? Math.round((player.audio?.currentTime || 0)*1000);
    player.events.push({state,generation:player.generation,position_ms:pos,buffering:player.buffering,...(error?{last_error:error}:{})});
    if(player.events.length>8) player.events.shift();
  }
  function createPlayer(opts = {}) {
    const format = parseFormat(opts); finite(opts.gain ?? 1,0,2);
    if (![16,32].includes(format.bits)) throw Object.assign(Error('invalid PCM depth'),{code:'invalid_argument'});
    if(players.size>=mediaLimit) throw Object.assign(Error('media instances full'),{code:'busy'});
    const id=createOutput(opts), player={id:nextId++,outputId:id,state:'idle',error:'',audio:null,blob:null,events:[],generation:0,loop:false,buffering:false,url:''};
    players.set(player.id,player); return player.id;
  }
  function teardownMedia(player) {
    if (player.audio) {
      const audio = player.audio; player.audio = null;
      audio.pause(); audio.removeAttribute('src'); audio.load();
      player.media?.disconnect(); player.media=null;
    }
    if (player.blob) URL.revokeObjectURL(player.blob);
    player.blob=null;
  }
  function stop(id) {
    const player = get(players, id);
    const pos = Math.round((player.audio?.currentTime || 0) * 1000);
    teardownMedia(player);
    player.generation++; player.loop=false; player.url='';
    publish(player,'stopped','',pos);
    return true;
  }
  function play(id, path, options = {}) {
    const player = get(players, id), out = output(player.outputId);
    if(typeof path!=='string' || !/^(\/|file:\/\/\/|https?:\/\/)/.test(path) || path.includes('\0')) throw Object.assign(Error('absolute audio path or HTTP URI is required'),{code:'invalid_argument'});
    if(options.loop!==undefined && typeof options.loop!=='boolean') throw Object.assign(Error('invalid loop'),{code:'invalid_argument'});
    teardownMedia(player); player.generation++; player.loop=options.loop === true;
    try {
      const audio = new Audio();
      player.audio=audio; player.url=path; audio.loop=player.loop;
      audio.crossOrigin='anonymous';
      if (/^https?:\/\//.test(path)) {
        const direct = new URLSearchParams(globalThis.location?.search).get('stream') === 'direct';
        audio.src = direct ? path : 'http://127.0.0.1:8092/stream?url=' + encodeURIComponent(path);
      }
      else {
        const file = path.replace(/^file:\/\//, '');
        const bytes = getModule().FS.readFile(file);
        const type = /\.aac$/i.test(file) ? 'audio/aac' : /\.wav$/i.test(file) ? 'audio/wav' : 'audio/mpeg';
        player.blob = URL.createObjectURL(new Blob([bytes], {type})); audio.src = player.blob;
      }
      audio.volume=1;
      player.media=ctx().createMediaElementSource(audio); player.media.connect(out.gain);
      if(options.position_ms) {
        audio.onloadedmetadata=()=>{if(player.audio===audio)audio.currentTime=options.position_ms/1000;};
        try{audio.currentTime=options.position_ms/1000;}catch{}
      }
      const failed = message => {
        if (player.audio !== audio) return;
        const pos = Math.round((audio.currentTime || 0) * 1000);
        teardownMedia(player); publish(player,'error',message,pos); log(message);
      };
      audio.onended = () => {
        if (player.audio === audio) {
          const pos = Math.round((audio.currentTime || 0) * 1000);
          player.buffering = false;
          teardownMedia(player); publish(player,'finished','',pos);
        }
      };
      audio.onwaiting = () => {
        if (player.audio === audio && !player.buffering) {
          player.buffering = true;
          publish(player, player.state);
        }
      };
      const clearBuffering = () => {
        if (player.audio === audio && player.buffering) {
          player.buffering = false;
          publish(player, player.state);
        }
      };
      audio.onplaying = clearBuffering;
      audio.oncanplay = clearBuffering;
      audio.onerror = () => failed('media error ' + (audio.error?.code || 'unknown'));
      player.buffering = false;
      if(options.paused) publish(player,'paused');
      else { publish(player,'playing'); audio.play().catch(error => failed(error.message)); }
      return true;
    } catch (error) { teardownMedia(player); publish(player,'error',error.message); throw error; }
  }
  function playerStatus(id) {
    const player = get(players, id), track = outputStatus(player.outputId);
    const result = {state:player.state,running:['playing','paused'].includes(player.state),last_error:player.error || 'ESP_OK',position_ms:Math.round((player.audio?.currentTime || 0)*1000),url:player.url || '',loop:player.loop,buffering:player.buffering,generation:player.generation,
      track:{queued_bytes:track.queued_bytes,in_flight_bytes:track.in_flight_bytes,consumed_frames:track.consumed_frames,missing_frames:track.missing_frames,last_error:track.last_error}};
    if (Number.isFinite(player.audio?.duration) && player.audio.duration > 0) result.duration_ms = Math.round(player.audio.duration*1000);
    return result;
  }
  function poll(id) {return get(players,id).events.shift() || false;}
  function closePlayer(id) { if(players.has(id)) { const out=get(players,id).outputId; teardownMedia(get(players,id)); players.delete(id); closeOutput(out); } return true; }
  function createSampler(opts = {}) {
    parseFormat(opts);
    const limit = finite(opts.limit_threshold ?? 0, 0, 1);
    if (limit >= 1) throw Object.assign(Error('limit threshold must be below one'),{code:'invalid_argument'});
    const config = {
      rate: finite(opts.sample_rate ?? 16000, 8000, 48000, true),
      max: finite(opts.max_voices ?? 6, 1, 16, true),
      budget: finite(opts.sample_budget_bytes ?? 2097152, 2, 2147483647, true),
      attack: finite(opts.attack_ms ?? 0, 0, 1000, true) / 1000,
      release: finite(opts.release_ms ?? 0, 0, 1000, true) / 1000,
      limit,
    };
    const id=createOutput({sample_rate:config.rate,gain:opts.gain ?? 1});
    const player = {id: nextId++, outputId: id, config, samples: new Map(), voices: new Map(), bytes: 0, started: false};
    samplers.set(player.id, player); return player.id;
  }
  function load(id, sampleId, bytes) {
    const player = get(samplers, id); finite(sampleId, -2147483648, 2147483647, true);
    const existing = player.samples.get(sampleId);
    if(!existing && player.samples.size>=64) throw Object.assign(Error('sample cannot be loaded'),{code:'no_memory'});
    const oldBytes = existing ? existing.byteLength : 0;
    if(!bytes || player.bytes - oldBytes + bytes.length > player.config.budget) throw Object.assign(Error('sample budget exceeded'),{code:'no_memory'});
    const buffer=makeBuffer(bytes,{sample_rate:player.config.rate,channels:1,bits:16});
    if(existing) {
      for(const [voiceId, voice] of [...player.voices.entries()]) {
        if(voice.sampleId === sampleId) stopVoice(id, voiceId);
      }
    }
    player.samples.set(sampleId, {buffer, byteLength: bytes.length});
    player.bytes = player.bytes - oldBytes + bytes.length;
    return true;
  }
  function unload(id, sampleId) {
    const player = get(samplers, id); finite(sampleId, -2147483648, 2147483647, true);
    const existing = player.samples.get(sampleId);
    if(!existing) throw Object.assign(Error('sample not found'),{code:'not_available'});
    for(const [voiceId, voice] of [...player.voices.entries()]) {
      if(voice.sampleId === sampleId) stopVoice(id, voiceId);
    }
    player.samples.delete(sampleId);
    player.bytes -= existing.byteLength;
    return true;
  }
  function start(id) {
    const player = get(samplers, id), out = output(player.outputId);
    if (player.started || player.samples.size === 0) throw Object.assign(Error('sample player cannot start'),{code:'invalid_state'});
    const gain = ctx().createGain(); gain.connect(out.gain); player.bus = gain;
    if (player.config.limit) {
      const limiter = ctx().createDynamicsCompressor();
      limiter.threshold.value = 20 * Math.log10(player.config.limit);
      limiter.knee.value = 0; limiter.ratio.value = 20;
      limiter.attack.value = 0; limiter.release.value = 0.05;
      limiter.connect(gain); player.limiter = limiter;
    }
    player.started = true; return true;
  }
  function stopVoice(id, voiceId) {
    const player = get(samplers, id), voice = player.voices.get(voiceId);
    if (voice) { player.voices.delete(voiceId); stopSource(voice); }
    return true;
  }
  function clear(id) { const player = get(samplers, id); for (const key of [...player.voices.keys()]) stopVoice(id, key); return true; }
  function trigger(id, sampleId, level = 1, delay = 0, duration = 0, rate = 1, loop = false) {
    const player = get(samplers, id), entry = player.samples.get(sampleId), buffer = entry?.buffer;
    if (!player.started || !buffer) throw Object.assign(Error('sample player is not ready'),{code:entry ? 'invalid_state' : 'not_available'});
    finite(level, 0, 1); finite(delay, 0, 1000, true); finite(duration, 0, 60000, true); finite(rate, 0.25, 4);
    if(typeof loop!=='boolean') throw Object.assign(Error('invalid loop'),{code:'invalid_argument'});
    if (player.voices.size >= player.config.max) stopVoice(id, player.voices.keys().next().value);
    const source = ctx().createBufferSource(), gain = ctx().createGain(), voiceId = nextId++;
    const at=ctx().currentTime+delay/1000, length=Math.min(loop?Infinity:buffer.duration/rate,duration?duration/1000:Infinity);
    const attack = Math.min(player.config.attack, length / 2), releaseTime = Math.min(player.config.release, length / 2);
    gain.gain.setValueAtTime(attack ? 0 : level, at);
    if (attack) gain.gain.linearRampToValueAtTime(level, at + attack);
    if (releaseTime && Number.isFinite(length)) { gain.gain.setValueAtTime(level, at + length - releaseTime); gain.gain.linearRampToValueAtTime(0, at + length); }
    source.buffer=buffer; source.playbackRate.value=rate; source.loop=loop;
    source.connect(gain); gain.connect(player.limiter || player.bus);
    player.voices.set(voiceId, {source, gain, sampleId});
    source.onended = () => { player.voices.delete(voiceId); source.disconnect(); gain.disconnect(); };
    source.start(at); if(Number.isFinite(length)) source.stop(at+length);
    return voiceId;
  }
  function closeSampler(id) {
    if (!samplers.has(id)) return true;
    const player = samplers.get(id); clear(id); player.bus?.disconnect(); player.limiter?.disconnect();
    samplers.delete(id); closeOutput(player.outputId); return true;
  }
  function closeOutput(id) {
    if (!outputs.has(id)) return true;
    const out = output(id);
    for (const source of out.sources) { source.onended = null; source.stop(); source.disconnect(); }
    out.gain.disconnect(); outputs.delete(id); return true;
  }
  function stopAll() {
    for (const id of players.keys()) stop(id);
    for (const id of samplers.keys()) clear(id);
    for (const out of outputs.values()) {
      for (const source of out.sources) { source.onended = null; source.stop(); source.disconnect(); }
      out.sources.clear(); out.nextTime = 0;
    }
  }
  function reset() {
    stopAll(); for (const id of [...players.keys()]) closePlayer(id);
    for (const id of [...samplers.keys()]) closeSampler(id);
    for (const id of [...outputs.keys()]) closeOutput(id);
  }
  const methods={
    openOutput:createOutput,closeOutput,setVolume,getVolume:()=>volume,setMute,getMute,setGain,stopOutput,
    outputInfo:id=>{const fmt=output(id).format;return {sample_rate:fmt.sample_rate,channels:fmt.channels,bits:fmt.bits,bytes_per_frame:fmt.channels*fmt.bits/8};},
    outputStatus,
    info:()=>({output:{sample_rate:16000,channels:1,bits:16,bytes_per_frame:2},tracks:{total:trackLimit,free:trackLimit-outputs.size},inputs:{total:0,free:0},decoders:{total:mediaLimit,free:mediaLimit-players.size},
      capabilities:{input:false,output:true,pcm:true,converter:false,meter:false,spectrum:false,reader:false,writer:false,decoder:false,decoder_formats:[],encoder:false,encoder_formats:[],player:true,sampler:true}}),
    createPlayer,play,stop,poll,playerStatus,closePlayer,createSampler,start,trigger,stopVoice,clear,unload,closeSampler,
    playerInfo:id=>{const fmt=output(get(players,id).outputId).format;return {sample_rate:fmt.sample_rate,channels:fmt.channels,bits:fmt.bits,bytes_per_frame:fmt.channels*fmt.bits/8};},
    samplerInfo:id=>{const p=get(samplers,id);return {sample_rate:p.config.rate,channels:1,bits:16,bytes_per_frame:2,max_voices:p.config.max,sample_budget_bytes:p.config.budget};},
    pause:id=>{const p=get(players,id);if(!p.audio)throw Object.assign(Error('player not playing'),{code:'invalid_state'});p.audio.pause();publish(p,'paused');return true;},
    resume:id=>{const p=get(players,id);if(!p.audio)throw Object.assign(Error('player not playing'),{code:'invalid_state'});const media=p.audio;publish(p,'playing');media.play().catch(e=>{if(p.audio===media){const pos=Math.round((media.currentTime||0)*1000);teardownMedia(p);publish(p,'error',e.message,pos);}});return true;},
    seek:(id,ms)=>{const p=get(players,id);finite(ms,0,2147483647,true);if(!p.audio)throw Object.assign(Error('player not playing'),{code:'invalid_state'});return play(id,p.url,{loop:p.loop,position_ms:ms,paused:p.state==='paused'});},
    playerGain:(id,value)=>setGain(get(players,id).outputId,value),
    sampleGain:(id,value)=>setGain(get(samplers,id).outputId,value),
    sampleStatus:id=>{const p=get(samplers,id);return {active_voices:p.voices.size,loaded_samples:p.samples.size,sample_bytes:p.bytes,sample_budget_bytes:p.config.budget,render_max_us:0,rendered_blocks:0,last_error:'ESP_OK'};},
  };
  return {
    outputs,players,samplers,unlock,reset,stopAll,createOutput,createPlayer,setVolume,closeOutput,closePlayer,poll,playerStatus,
    play(id,path,options){try{play(id,path,options);return '';}catch(e){return e.message;}},stop,
    call(method,args,bytes){
      if(method==='load')return load(args[0],args[1],bytes);
      if(method==='write')return write(args[0],bytes);
      if(!Object.hasOwn(methods,method))throw Error('unknown audio operation');
      return methods[method](...(Array.isArray(args)?args:[]));
    },
  };
}
if (typeof module !== 'undefined') module.exports = {createSimAudio};
