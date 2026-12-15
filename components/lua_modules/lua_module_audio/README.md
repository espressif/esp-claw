# 音频模块

`audio` 提供 PCM 硬件端点、媒体/流式编解码、频谱分析、样本音效混音以及 `audio.utils` 同步/异步便捷接口。

## API

| 函数 | 说明 |
| --- | --- |
| `audio.info()` | 返回硬件格式、轨道/采集/媒体配额与 `capabilities` 表 |
| `audio.open_input([opts])` | 打开共享采集订阅者，返回 `input` 对象 |
| `audio.open_output([opts])` | 打开独立混音输出音轨，返回 `output` 对象 |
| `audio.decoder(path_or_uri[, opts])` | 打开文件或 HTTP/HTTPS 流媒体解码器，返回 `decoder` 对象 |
| `audio.stream_decoder(opts)` | 创建同步流式解码器（`"aac"`/`"opus"`/`"pcm"`/`"g711a"`/`"g711u"`） |
| `audio.encoder(opts)` | 创建 WAV/AAC 文件编码器（`"wav"`/`"aac"`） |
| `audio.stream_encoder(opts)` | 创建同步流式编码器（`"aac"`/`"opus"`） |
| `audio.analyzer(opts)` | 创建数据驱动的 RMS/峰值/FFT 频谱分析器 |
| `audio.sample_player([opts])` | 创建低延迟多声部原生样本播放器，占用一条 APP 音轨 |
| `audio.set_output_volume(percent)` | 设置全局硬件输出音量（`0..100`） |
| `audio.get_output_volume()` | 读取当前全局硬件输出音量 |
| `audio.set_input_gain(gain_db)` | 设置全局硬件输入增益（`0..42` dB） |
| `audio.get_input_gain()` | 读取当前全局硬件输入增益 |
| `audio.pcm.gain(buf, bytes_or_nil, gain[, end_gain])` | 对 16-bit PCM 原地施加线性/斜坡增益（`0..8`） |
| `audio.pcm.mix(dst_buf, src[, bytes[, gain]])` | 将 16-bit PCM 源混入目标缓冲并饱和限幅（`gain` `0..8`） |
| `audio.pcm.tone(buf, bytes_or_nil, opts)` | 生成波形写入 16-bit PCM 缓冲并返回续接 `phase` |
| `audio.utils.player([opts])` | 创建自带音轨与后台解码任务的异步媒体播放器 |
| `audio.utils.play_tone(freq_hz, duration_ms[, opts])` | 同步生成指定频率波形并播放至排水完成 |
| `audio.utils.measure(duration_ms[, opts])` | 同步采集指定时长并返回最后一个分析结果表 |
| `audio.utils.record(path, duration_ms[, opts])` | 同步采集并编码保存为 WAV/AAC 文件 |
| `audio.utils.decode(path_or_uri[, opts])` | 同步整段解码为 `IPC_buffer, bytes` |

## 播放文件或网络媒体

```lua
local audio, storage = require("audio"), require("storage")
local path = storage.join_path(storage.get_root_dir(), "music.wav")
local player <close> = assert(audio.utils.player({gain = 0.8}))
assert(player:play(path, {wait = true}))
```

`audio.utils.player([opts])` 可指定输出格式 `{sample_rate?, channels?, bits?, gain=1}`，默认采用输出硬件采样率与声道数（无输出硬件时为 16 kHz、1 声道、16 bit）。`player:play(path_or_uri[, opts])` 接受允许读取的绝对路径、`file:///...`、HTTP 或 HTTPS URI；`wait=true` 阻塞至播放结束或出错，与 `loop=true` 互斥。

播放器拥有独立音轨并在 C 后台任务解码播放。`play()` 切歌时停止旧源；`stop()`、`pause()`、`resume()`、`seek(position_ms)`、`set_gain(0..2)` 控制当前实例（`seek` 仅在已打开媒体且非 `idle`/`stopped` 状态下有效）。`poll()` 每次弹出一个事件 `{generation, state, position_ms, last_error?}`（队列容量 8，无事件返回 `false`）；`status()` 返回 `{state, generation, running, loop, position_ms, duration_ms?, last_error, music_info?, track}`，其中 `track` 含 `{queued_bytes, in_flight_bytes, consumed_frames, missing_frames, last_error}`。`close()` 幂等并支持 `<close>` 与 `require("wait").any(...)`。

## 显式 PCM 组合

```lua
local audio = require("audio")
local ipc, storage = require("thread").ipc, require("storage")
local path = storage.join_path(storage.get_root_dir(), "music.wav")
local fmt = {sample_rate = 16000, channels = 1, bits = 16}
local source <close> = assert(audio.decoder(path, fmt))
local output <close> = assert(audio.open_output(fmt))
local block <close> = assert(ipc.buffer(640))
while true do
    local bytes, eof = source:read_into(block)
    assert(bytes, eof)
    if bytes > 0 then assert(output:write_from(block, bytes) == bytes) end
    if eof then break end
end
assert(output:flush())
```

PCM 统一为有符号小端交错声道，支持 `16`/`32` bit、`1`/`2` 声道、`8000..192000` Hz。所有字节数与 `offset` 必须按完整 PCM 帧对齐。`open_input`/`open_output` 默认继承对应硬件采样率与声道数（`bits` 默认 16）；`decoder`、`stream_decoder`、`player` 默认采用输出侧采样率与声道数（缺少输出硬件时为 16 kHz、单声道）；`audio.utils` 默认 16 kHz、单声道、16 bit。`analyzer` 与编码器必须显式传入 `sample_rate`。

| 对象或方法 | 用法与结果 |
| --- | --- |
| `audio.open_input([opts])` | 独占一个 APP 采集订阅者；opts 支持格式与 `buffer_ms`（`1..1000` ms） |
| `input:read_into(buf[, bytes[, timeout_ms]])` | 返回实际读取字节数；可短读，单次最多读取约 20 ms 源 PCM |
| `input:read(bytes[, timeout_ms])` | 返回 PCM 字符串，单次请求上限 64 KiB |
| `input:set_gain(gain)` | 实例软件增益，范围 `0..8` |
| `input:flush()` | 丢弃已排队输入数据 |
| `input:info()` / `input:status()` | 格式信息，以及 `{available_bytes, dropped_bytes, last_error}` |
| `audio.open_output([opts])` | 独占一个 APP 音轨；opts 支持格式与 `gain`（`0..2`，默认 1） |
| `output:write(pcm[, timeout_ms])` | 写入字符串，返回实际接受字节数 |
| `output:write_from(buf[, bytes[, timeout_ms[, offset]]])` | 从 `ipc.buffer` 写入，`offset` 从 0 起；短写后由调用方推进 `offset` |
| `output:set_gain(gain)` | 实例软件增益，范围 `0..2` |
| `output:flush([timeout_ms])` | 排出转换尾部并等待 ring 与 codec 在途写入完成；默认超时 5000 ms |
| `output:stop()` | 丢弃 pending 与排队数据并开启新段，后续可继续写入 |
| `output:info()` / `output:status()` | 格式信息，以及 `{queued_bytes, capacity_bytes, in_flight_bytes, pending_input_bytes, pending_output_bytes, queued_ms, consumed_frames, missing_frames, last_error}` |
| `audio.decoder(path_or_uri[, opts])` | 独占一个媒体实例（不占音轨）；`buffer_bytes` 默认 8192，上限 64 KiB |
| `decoder:read_into(buf[, bytes[, timeout_ms]])` | 读入 `ipc.buffer`，返回 `bytes, eof` |
| `decoder:read(bytes[, timeout_ms])` | 返回 `pcm, eof`，单次请求上限 64 KiB |
| `decoder:seek(position_ms)` | 跳转至指定毫秒位置（`>= 0`）并清空已缓冲 PCM |
| `decoder:status()` | 返回 `{state, eof, available_bytes, position_ms, duration_ms?, format, last_error, music_info?}` |

端点与媒体 `decoder` 的 `close()` 幂等并支持 `<close>`。输入错误前先读尽已有有效 PCM，错误不伪装为 EOF。`timeout_ms` 省略时阻塞等待进度或终态；`0` 为非阻塞；正数为总时间预算（超时可返回 0 或部分进度）。`input`、`output`、`decoder`、`player` 均可放入 `require("wait").any(...)`，关闭后处于终态就绪。UI 持续运行时，逐帧 PCM 供数应放到独立 worker 或改用原生 `player`/`sample_player`。

## 应用供数的流式编解码

流式对象在当前 job 内同步执行，不打开文件/网络也不创建后台任务。当前支持的编码/解码格式通过 `audio.info().capabilities.stream_encoder_formats` 与 `stream_decoder_formats` 查询。

```lua
local audio = require("audio")
local encoder <close> = assert(audio.stream_encoder({
    format = "opus", sample_rate = 16000, channels = 1, frame_ms = 20,
}))
local packets = assert(encoder:encode(pcm))
local tail_packets = assert(encoder:finish())
```

| API | 契约 |
| --- | --- |
| `audio.stream_encoder(opts)` | `format` 为 `"aac"` 或 `"opus"`；`sample_rate` 必填，输入 `bits` 须为 16；支持 `channels`、`out_sample_rate`、`out_channels`、`bitrate`（`0..510000`），`"opus"` 另支持 `frame_ms`（`10`/`20`/`40`/`60`，默认 20） |
| `encoder:encode(buf_or_string[, bytes])` | 消费全部输入并返回完整编码包数组；不满一帧暂存，单次上限 16 KiB |
| `encoder:finish()` | 排转换尾部并补零完成最后一帧，返回尾包数组；重复调用返回空数组 |
| `encoder:info()` | 返回 `{state, format, input_frames, padding_frames, bytes, packets, duration_ms, last_error}` |
| `audio.stream_decoder(opts)` | `format` 为 `"aac"`、`"opus"`、`"pcm"`、`"g711a"` 或 `"g711u"`；输出格式可指定 `sample_rate`、`channels`、`bits` |
| `decoder:decode_into(encoded_string, out_buf)` | 返回 `consumed_bytes, produced_bytes`；输出缓冲满时可部分消费，调用方从 `consumed_bytes` 续传 |
| `decoder:finish()` | 声明输入结束；若存在未完整帧则报 `decode_error`。随后传空串 `""` 调用 `decode_into` 排出 pending 与转换尾部 |
| `decoder:status()` | 返回 `{state, eof, pending_bytes, pending_source_bytes, pending_encoded_bytes, consumed_bytes, produced_bytes, last_error, format}` |
| `stream:reset()` / `stream:close()` | `reset()` 丢弃 pending 并重置；`close()` 幂等且不补尾帧 |

`"aac"` 编码输出 ADTS；解码支持单 `raw_data_block` 的 ADTS 帧，不支持 `frame_ms`。`"opus"` 每次传入一个完整包（最大 8192 B），消费量为 0 或整包长度。`"pcm"`/`"g711a"`/`"g711u"`/`"opus"` 均须指定 `src_sample_rate` 与 `src_channels`；`"pcm"` 源固定 16 bit，G711 源固定 `8000` Hz，`"opus"` 源支持 `8000`/`12000`/`16000`/`24000`/`48000` Hz。运行错误后仅可 `reset()` 或 `close()`。

## 文件编码与同步组合

```lua
local audio, storage = require("audio"), require("storage")
local path = storage.join_path(storage.get_root_dir(), "out.wav")
local encoder <close> = assert(audio.encoder({path = path, sample_rate = 16000}))
assert(encoder:write(pcm))
local info = assert(encoder:finish())
```

`audio.encoder(opts)` 要求 `path` 与 `sample_rate` 必填，支持 `"wav"` 与 `"aac"`（可通过 `.wav`/`.aac` 后缀推断或由 `format` 指定，支持 `channels`、`out_sample_rate`、`out_channels`、`bitrate`；不支持裸 Opus 文件）。`write(buf_or_string[, bytes])` 单次上限 16 KiB，返回实际接受字节数；`finish()` 补齐末帧、回写容器头并关闭文件，返回含 `path` 与 `bytes` 的信息表（幂等）；`close()` 只释放资源，不隐式 `finish()`。

| `audio.utils` 函数 | 结果 |
| --- | --- |
| `play_tone(freq_hz, duration_ms[, opts])` | 播放波形并 `flush` 至提交完成，成功返回 `true`；`opts` 支持格式、`gain`（`0..1`）与 `wave` |
| `measure(duration_ms[, opts])` | 同步采集并返回最后一个分析结果表；`opts` 支持格式、`buffer_ms` 与 `analyzer` 选项 |
| `record(path, duration_ms[, opts])` | 采集指定时长并完成 `"wav"`/`"aac"` 文件，返回 `encoder` 信息表 |
| `decode(path_or_uri[, opts])` | 整段解码，返回 `IPC_buffer, bytes`；`max_bytes` 默认 2 MiB，`buffer_bytes` 默认 8192（上限 64 KiB），超限返回 `no_memory` |

`duration_ms` 为正整数且不超过 1 小时（3600000 ms）；`measure` 时长须覆盖至少一个分析窗口；`record` 在验证输入与编码器后才打开目标文件，并丢弃初始化期间积压输入。

## 分析与 PCM 工具

`audio.analyzer({sample_rate, channels=1, bits=16, fft_size=512, hop_size?, bands=16, min_hz?, max_hz?, min_db=-80, max_db=0, smoothing=0, remove_dc=true})` 仅处理传入数据，不占硬件。

- `push(buf_or_string[, bytes])`：单次上限 64 KiB；满一个 `hop_size` 时返回结果表，否则返回 `false`。
- `last()`：返回最近结果，尚无结果时返回 `false`；`reset()` 清空窗口与平滑状态；`close()` 幂等。
- `fft_size` 支持 `64..1024` 的 2 次幂（`0` 表示仅计算电平，此时 `hop_size` 默认为 `sample_rate // 10`）；`smoothing` 范围为 `[0, 1)`，`min_db < max_db`。
- 结果表含 `rms`、`rms_db`、`peak`、`peak_db`；启用 FFT 时另含 `bands`（长度等于 `bands` 的 `0..255` 整数数组）、`peak_freq_hz`、`peak_band_db`、`fft_size`、`sample_rate`。`remove_dc` 仅作用于频谱。

`audio.pcm.gain(buf, bytes_or_nil, gain[, end_gain])` 与 `audio.pcm.mix(dst_buf, src[, bytes[, gain=1]])` 支持 `0..8` 增益（`mix` 的 `src` 可为 `ipc.buffer` 或字符串）。`audio.pcm.tone(buf, bytes_or_nil, opts)` 中 `opts` 支持 `freq_hz`（必填，须低于 Nyquist）、`sample_rate=16000`、`channels=1`、`bits=16`、`gain=0.5`（`0..1`）、`wave="sine"`（`"sine"`/`"square"`/`"triangle"`/`"noise"`）、`phase=0`（`[0, 1)`），返回供下次续接的 `phase`。

## 原生样本音效

`audio.sample_player({source_rate=16000, sample_budget_bytes=2097152, max_voices=6, attack_ms=0, release_ms=0, limit_threshold=0, gain=1})` 独占一条 APP 音轨，其中 `limit_threshold` 须 `< 1`（`[0, 1)`），`gain` 范围 `0..2`。

先通过 `load(id, buf_or_string[, bytes])` 装载最多 64 个单声道 16-bit 样本（`id` 为整数），至少装载 1 个样本后调用 `start()` 启动渲染任务。之后可用 `trigger(id[, {gain=1, delay_ms=0, duration_ms=0, rate=1, loop=false}])` 触发发声并获得 `voice` 句柄（`gain` 范围 `0..1`，`rate` `0.25..4`）；`stop(voice)` 停止本实例该次发声；`clear()` 停止全部声音；`set_gain(0..2)` 调整总增益；`status()` 返回 `{active_voices, loaded_samples, sample_bytes, sample_budget_bytes, render_max_us, rendered_blocks, error}`；`close()` 停止并释放资源。

## 硬件、资源与错误

- 全局控制：`audio.set_output_volume(0..100)` / `get_output_volume()`、`audio.set_input_gain(0..42)` / `get_input_gain()`。
- 配额查询：`audio.info()` 返回 `{output?, input?, tracks={total, free}, inputs={total, free}, decoders={total, free}, capabilities={input, output, pcm, analyzer, decoder, stream_decoder, stream_decoder_formats, encoder, player, sample_player, stream_encoder, stream_encoder_formats}}`。`open_output`、`utils.player`、`sample_player` 各占 1 条音轨；`decoder` 与 `utils.player` 共用媒体实例额度。
- 错误行为：无 codec 时仍注册所有软件 API，硬件构造与硬件控制返回 `nil, {code="not_available", message=...}`；资源池满返回 `busy`，内存或栈余量不足返回 `no_memory`，状态错误返回 `invalid_state`，参数错误抛 Lua 异常。

示例见 [examples](examples/)。
