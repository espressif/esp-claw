import assert from 'node:assert/strict'
import test from 'node:test'
import { createSimAudio } from '../../../tools/lua_lvgl_web_sim/sim/audio.js'

class Node {
  gain = {value:1,setValueAtTime(){},linearRampToValueAtTime(){}}
  playbackRate = {value:1}
  connect() {}
  disconnect() {this.disconnected=true}
  start(at) {this.at=at}
  stop(at) {this.until=at;this.stopped=true}
}
globalThis.AudioContext=class {
  currentTime=0
  destination={}
  constructor(){globalThis.AudioContext.latest=this}
  createGain(){return new Node()}
  createBufferSource(){return new Node()}
  createMediaElementSource(){return new Node()}
  createBuffer(channels,frames,rate){
    const data=Array.from({length:channels},()=>new Float32Array(frames))
    return {duration:frames/rate,sampleRate:rate,getChannelData:index=>data[index]}
  }
  resume(){return Promise.resolve()}
}
globalThis.Audio=class {
  currentTime=0
  play(){return new Promise((resolve,reject)=>{this.resolve=resolve;this.reject=reject})}
  pause(){}
  load(){}
  removeAttribute(){}
}
const setup=()=>createSimAudio(()=>({FS:{readFile:()=>new Uint8Array([1,2])}}))
const pcm=new Uint8Array(3200)

test('output player and sampler own independent tracks and close only their own resources',()=>{
  const s=setup(),out=s.call('openOutput',[{}]),sampler=s.call('createSampler',[{}]),player=s.createPlayer()
  assert.equal(s.call('info').tracks.free,0)
  assert.throws(()=>s.createOutput(),error=>error.code==='busy')
  s.call('load',[sampler,1],pcm);s.call('start',[sampler]);assert.equal(s.play(player,'/sound.aac'),'')
  assert.equal(s.call('write',[out],pcm),3200)
  s.closeOutput(out);assert.equal(s.call('info').tracks.free,1)
  assert.equal(s.playerStatus(player).state,'playing')
  s.closePlayer(player);assert.equal(s.call('info').tracks.free,2)
  assert.equal(s.call('sampleStatus',[sampler]).loaded_samples,1)
  s.call('closeSampler',[sampler]);s.call('closeSampler',[sampler]);assert.equal(s.outputs.size,0)
})
test('media admission and invalid constructors roll back without consuming tracks',()=>{
  const s=setup()
  assert.throws(()=>s.createOutput({bits:24}),error=>error.code==='invalid_argument')
  assert.throws(()=>s.call('createSampler',[{sample_rate:1}]),/invalid/)
  assert.equal(s.outputs.size,0)
  const first=s.createPlayer(),second=s.createPlayer()
  assert.throws(()=>s.createPlayer(),error=>error.code==='busy')
  assert.equal(s.call('info').decoders.free,0);assert.equal(s.outputs.size,2)
  s.closePlayer(first);const replacement=s.createPlayer();s.closePlayer(replacement);s.closePlayer(second)
  assert.equal(s.call('info').decoders.free,2);assert.equal(s.outputs.size,0)
})
test('sample budgets reject atomically and stale voices cannot stop replacements',()=>{
  const s=setup(),id=s.call('createSampler',[{max_voices:1,sample_budget_bytes:3200}])
  assert.deepEqual(s.call('samplerInfo',[id]),{sample_rate:16000,channels:1,bits:16,bytes_per_frame:2,max_voices:1,sample_budget_bytes:3200})
  s.call('load',[id,7],pcm)
  assert.throws(()=>s.call('load',[id,8],pcm),error=>error.code==='no_memory')
  assert.equal(s.call('sampleStatus',[id]).sample_bytes,3200)
  s.call('start',[id]);const first=s.call('trigger',[id,7,0.5,100,60,2])
  const old=s.samplers.get(id).voices.get(first)
  assert.equal(old.source.playbackRate.value,2);assert.equal(old.source.at,0.1);assert.ok(Math.abs(old.source.until-0.15)<1e-9)
  const second=s.call('trigger',[id,7]);assert.equal(old.source.stopped,true)
  s.call('stopVoice',[id,first]);assert.equal(s.samplers.get(id).voices.has(second),true)
  s.call('stopVoice',[id,second]);assert.equal(s.call('sampleStatus',[id]).active_voices,0)
  // Runtime sample replacement and unloading stop active voices and reclaim budget.
  const loopVoice=s.call('trigger',[id,7,1,0,0,1,true])
  assert.throws(()=>s.call('load',[id,7],new Uint8Array(3202)),error=>error.code==='no_memory')
  assert.equal(s.call('sampleStatus',[id]).active_voices,1)
  assert.equal(s.call('load',[id,7],new Uint8Array(1600)),true)
  assert.equal(s.samplers.get(id).voices.get(loopVoice),undefined)
  assert.equal(s.call('sampleStatus',[id]).sample_bytes,1600)
  const freshVoice=s.call('trigger',[id,7,1,0,0,1,true])
  assert.equal(s.samplers.get(id).voices.has(freshVoice),true)
  assert.equal(s.call('unload',[id,7]),true)
  assert.equal(s.call('sampleStatus',[id]).loaded_samples,0)
  assert.equal(s.call('sampleStatus',[id]).sample_bytes,0)
  assert.throws(()=>s.call('unload',[id,7]),error=>error.code==='not_available')
  assert.equal(s.call('sampleStatus',[id]).last_error,'ESP_OK')
  assert.throws(()=>s.call('trigger',[id,7]),error=>error.code==='not_available')
  assert.equal(s.call('load',[id,8],pcm),true)
  s.reset();assert.equal(s.samplers.size,0);assert.equal(s.outputs.size,0)
})
test('player state survives event draining seek and obsolete playback rejection',async()=>{
  const s=setup(),player=s.createPlayer({gain:0.5})
  assert.deepEqual(s.call('playerInfo',[player]),{sample_rate:16000,channels:1,bits:16,bytes_per_frame:2})
  assert.equal(s.play(player,'/sound.aac',{loop:true}),'')
  const first=s.players.get(player).audio,out=s.players.get(player).outputId
  assert.match(first.src,/^blob:/);assert.equal(first.loop,true)
  s.setVolume(40);assert.equal(s.outputs.get(out).gain.gain.value,0.2)
  assert.equal(s.call('getMute'),false);assert.equal(s.call('setMute',[true]),true)
  assert.equal(s.call('getMute'),true);assert.equal(s.outputs.get(out).gain.gain.value,0)
  assert.equal(s.call('setMute',[false]),true);assert.equal(s.outputs.get(out).gain.gain.value,0.2)
  assert.throws(()=>s.call('setMute',['yes']),error=>error.code==='invalid_argument')
  assert.equal(s.call('info').capabilities.converter,false)
  assert.equal(s.call('info').capabilities.meter,false)
  assert.equal(s.call('info').capabilities.spectrum,false)
  assert.equal(s.call('info').capabilities.analyzer,undefined)
  first.onwaiting();assert.equal(s.playerStatus(player).buffering,true)
  first.onplaying();assert.equal(s.playerStatus(player).buffering,false)
  while(s.poll(player)){}
  assert.equal(s.poll(player),false);assert.equal(s.playerStatus(player).state,'playing')
  const generation=s.playerStatus(player).generation
  s.call('seek',[player,80]);assert.ok(s.playerStatus(player).generation>generation)
  assert.equal(s.playerStatus(player).position_ms,80)
  first.reject(Error('obsolete request'));await Promise.resolve()
  assert.equal(s.playerStatus(player).state,'playing')
  s.call('playerGain',[player,2]);assert.equal(s.outputs.get(out).gain.gain.value,0.8)
  for(let i=0;i<12;i++){s.call('pause',[player]);s.call('resume',[player])}
  let events=0;while(s.poll(player))events++
  assert.equal(events,8);s.reset();assert.equal(s.players.size,0);assert.equal(s.outputs.size,0)
})
test('player events omit spurious stopped, preserve finish position, and enforce sampler/player validation',()=>{
  const s=setup()
  assert.deepEqual(s.call('info').output,{sample_rate:16000,channels:1,bits:16,bytes_per_frame:2})
  const p1=s.createPlayer(),p2=s.createPlayer()
  assert.throws(()=>s.createPlayer({bits:24}),error=>error.code==='invalid_argument')
  assert.equal(s.play(p1,'/sound.aac'),'')
  const firstEvent=s.poll(p1)
  assert.equal(firstEvent.state,'playing');assert.equal(s.poll(p1),false)
  const audioObj=s.players.get(p1).audio
  audioObj.currentTime=1.25;audioObj.onended()
  const fin=s.poll(p1)
  assert.equal(fin.state,'finished');assert.equal(fin.position_ms,1250);assert.equal(s.poll(p1),false)
  assert.equal(s.play(p1,'/sound.aac',{loop:true}),'')
  const genBeforeStop=s.playerStatus(p1).generation
  assert.equal(s.playerStatus(p1).duration_ms,undefined)
  assert.equal(typeof s.playerStatus(p1).track.consumed_frames,'number')
  s.stop(p1)
  const st=s.playerStatus(p1)
  assert.equal(st.state,'stopped');assert.equal(st.loop,false);assert.equal(st.generation,genBeforeStop+1)
  assert.equal(s.poll(p1).state,'playing');assert.equal(s.poll(p1).state,'stopped');assert.equal(s.poll(p1),false)
  assert.equal(s.play(p2,'/sound.aac'),'')
  s.poll(p2);s.call('pause',[p2]);assert.equal(s.poll(p2).state,'paused')
  s.call('seek',[p2,500])
  assert.equal(s.poll(p2).state,'paused');assert.equal(s.poll(p2),false)
  assert.throws(()=>s.call('createSampler',[{limit_threshold:1}]),error=>error.code==='invalid_argument')
  const emptySampler=s.call('createSampler',[{}])
  assert.throws(()=>s.call('start',[emptySampler]),error=>error.code==='invalid_state')
  s.reset();assert.equal(s.players.size,0);assert.equal(s.outputs.size,0)
})
test('PCM writes preserve stereo 32-bit frames and report bounded short writes',()=>{
  const s=setup(),id=s.createOutput({sample_rate:48000,channels:2,bits:32})
  const data=new Uint8Array(32),view=new DataView(data.buffer)
  view.setInt32(0,2147483647,true);view.setInt32(4,-2147483648,true)
  assert.equal(s.call('write',[id],data),32)
  const source=[...s.outputs.get(id).sources][0]
  assert.equal(source.buffer.sampleRate,48000)
  assert.equal(source.buffer.getChannelData(0)[0],1);assert.equal(source.buffer.getChannelData(1)[0],-1)
  assert.throws(()=>s.call('write',[id],new Uint8Array(3)),/PCM/)
  const block=new Uint8Array(100000),written=s.call('write',[id],block)
  assert.ok(written>0 && written<block.length && written%8===0)
  assert.equal(s.call('write',[id],data),0)
  assert.ok(s.call('outputStatus',[id]).queued_bytes<=s.call('outputStatus',[id]).capacity_bytes)
  s.call('stopOutput',[id]);assert.equal(s.call('outputStatus',[id]).queued_bytes,0)
  assert.equal(s.call('write',[id],data),32);s.reset()
})
test('looping samples and invalid triggers preserve active voices',()=>{
  const s=setup(),id=s.call('createSampler',[{max_voices:1}])
  assert.throws(()=>s.call('load',[id,1],new Uint8Array(3)),/PCM/)
  s.call('load',[id,1],pcm);s.call('start',[id]);const voice=s.call('trigger',[id,1,1,0,0,1,true])
  const source=s.samplers.get(id).voices.get(voice).source
  assert.equal(source.loop,true);assert.equal(source.until,undefined)
  assert.throws(()=>s.call('trigger',[id,1,1,0,0,Infinity]),/invalid/)
  assert.throws(()=>s.call('trigger',[id,1,1,0,0,1,'invalid']),/invalid/)
  assert.equal(s.samplers.get(id).voices.has(voice),true)
  s.reset();assert.equal(s.outputs.size,0)
})
