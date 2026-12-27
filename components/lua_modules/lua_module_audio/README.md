# 音频模块

`audio` 提供硬件控制、异步媒体播放器、多声部样本播放器、实时 PCM 输入输出流、媒体文件读写、内存同步编解码器及电平/频谱分析器。

## API

| 函数 | 说明 |
| --- | --- |
| `audio.info()` | 返回硬件默认格式、轨道/采集/媒体配额与 `capabilities` 表 |
| `audio.output_volume([percent])` | 读取或设置全局输出音量（`0..100` 整数） |
| `audio.output_mute([muted])` | 读取或设置全局输出静音（`boolean`） |
| `audio.input_gain([gain_db])` | 读取或设置全局输入增益（`0..42` dB） |
| `audio.input_mute([muted])` | 读取或设置全局输入静音（`boolean`） |
| `audio.player([opts])` | 创建自带音轨与后台解码任务的异步媒体播放器 |
| `audio.sampler([opts])` | 创建低延迟多声部内存样本播放器，占用一条 APP 音轨 |
| `audio.open_input([opts])` | 打开共享采集订阅者，返回 `input` 流对象 |
| `audio.open_output([opts])` | 打开独立混音输出音轨，返回 `output` 流对象 |
| `audio.reader(path_or_uri[, opts])` | 打开文件或 HTTP/HTTPS 媒体流，解码输出为 PCM |
| `audio.writer(path, opts)` | 将输入 PCM 编码并封装写入 WAV 或 AAC 文件 |
| `audio.decoder(opts)` | 创建内存同步流式解码器（`"aac"`/`"mp3"`/`"opus"`/`"pcm"`/`"g711a"`/`"g711u"`） |
| `audio.encoder(opts)` | 创建内存同步流式编码器（`"aac"`/`"opus"`） |
| `audio.converter(opts)` | 创建独立的流式 PCM 重采样/声道/位深转换器 |
| `audio.meter(opts)` | 创建时域 RMS/峰值电平计（支持挂载到 `player`） |
| `audio.spectrum(opts)` | 创建对数频带 FFT 频谱分析器（支持挂载到 `player`） |
| `audio.pcm.tone(buf, bytes_or_nil, opts)` | 生成波形写入 16-bit PCM 缓冲并返回续接 `phase` |
| `audio.pcm.gain(buf, bytes_or_nil, gain[, end_gain])` | 对 16-bit PCM 原地施加线性/斜坡增益（`0..8`） |
| `audio.pcm.mix(dst_buf, src[, bytes[, gain]])` | 将 16-bit PCM 源混入目标缓冲并饱和限幅（`gain` `0..8`） |

## 统一契约与动词语义

- **静态信息 `info()` vs 动态状态 `status()`**：所有对象均通过 `info()` 返回创建后不变的静态格式与配置（`{sample_rate, channels, bits, bytes_per_frame, ...}`），通过 `status()` 返回运行期状态（`{state, last_error, ...}`）。
- **双格式配置**：`converter`、`decoder`、`encoder`、`writer` 统一接收 `{input = {...}, output = {...}}` 格式子表，可直接传入其他对象的 `:info()`。
- **控制动词**：`clear()` 立即丢弃缓冲或停止声部；`drain([timeout_ms])` 等待输出排空至硬件；`finish()` 声明输入结束并排出尾部/封包写头；`reset()` 清空纯软件状态机以便复用；`close()` 幂等并支持 `<close>`。
- **格式默认规则**：PCM 为有符号小端交错格式，支持 `16`/`32` bit、`1`/`2` 声道、`8000..192000` Hz；所有字节数与 `offset` 须按完整帧对齐。`open_input` 默认继承采集硬件格式；`open_output`、`player`、`reader` 与 `decoder.output` 默认采用输出硬件格式（无输出硬件时为 16 kHz、单声道、16 bit）；`meter`、`spectrum`、`converter.input`、`encoder.input`、`writer.input` 须显式传入 `sample_rate`。

## 播放文件或网络媒体

```lua
local audio, storage = require("audio"), require("storage")
local path = storage.join_path(storage.get_root_dir(), "music.wav")
local player <close> = assert(audio.player({gain = 0.8}))
local spectrum <close> = assert(audio.spectrum(player:info()))
assert(player:attach_tap(spectrum))
assert(player:play(path, {wait = true}))
```

`audio.player([opts])` 接受 `{sample_rate?, channels?, bits?, gain=1}` 并独占一条音轨及媒体额度。`player:play(path_or_uri[, opts])` 接受允许读取的绝对路径、`file:///...`、HTTP 或 HTTPS URI；`wait=true` 阻塞至终态（与 `loop=true` 互斥），`start_ms`（`>= 0`）指定起播位置，`timeout_ms`（`100..120000`，默认 10000）设置连接/读流超时，`headers` 传入自定义 HTTP 请求头（最多 16 项）。

- 控制方法：`stop()`、`pause()`、`resume()`、`seek(position_ms)`（非 `idle`/`stopped` 有效；支持原位 seek 与失败回退重开）、`set_gain(0..2)`、`close()`。
- 监听挂载：`player:attach_tap(tap_or_nil)` 可在播放前后动态挂载/替换格式匹配的 `audio.meter` 或 `audio.spectrum`，传 `nil` 卸载；单实例独占，挂载期禁止手动 `:push()`，持有句柄关闭时自动卸载，`play`/`stop`/`seek`/循环重开时自动 `reset`。
- 状态与事件：`info()` 返回 `{sample_rate, channels, bits, bytes_per_frame}`；`poll()` 弹出 `{generation, state, position_ms, buffering, last_error?, error_code?, http_status?}`（容量 8，空返回 `false`）；`status()` 返回 `{state, generation, running, loop, buffering, uri?, position_ms, duration_ms?, last_error, error_code?, http_status?, music_info?, track}`。支持 `require("wait").any(...)`。

## 硬件实时流与媒体读写

```lua
local audio = require("audio")
local ipc, storage = require("thread").ipc, require("storage")
local path = storage.join_path(storage.get_root_dir(), "music.wav")
local source <close> = assert(audio.reader(path, {sample_rate = 16000, channels = 1, bits = 16}))
local output <close> = assert(audio.open_output(source:info()))
local block <close> = assert(ipc.buffer(640))
while true do
    local bytes, eof = assert(source:read_into(block))
    if bytes > 0 then assert(output:write(block, bytes) == bytes) end
    if eof then break end
end
assert(output:drain())
```

| 对象与方法 | 说明 |
| --- | --- |
| `audio.open_input([opts])` | 独占 APP 采集订阅者；opts 支持格式与 `buffer_ms`（`1..1000` ms）；`info()` 返回 `{..., buffer_ms}` |
| `input:read_into(buf[, bytes[, timeout_ms]])` / `input:read(bytes[, timeout_ms])` | 读取源 PCM；`clear()` 丢弃排队数据；`set_gain(0..8)` 调整软件增益；`status()` 返回 `{available_bytes, dropped_bytes, last_error}` |
| `audio.open_output([opts])` | 独占 APP 音轨；opts 支持格式与 `gain`（`0..2`） |
| `output:write(buf_or_str[, bytes[, timeout_ms[, offset]]])` | 统一支持 `ipc.buffer` 或字符串写入（`offset` 从 0 起），返回实际接受字节数 |
| `output:drain([timeout_ms])` / `output:clear()` | `drain` 排空转换尾部并等待 ring 与硬件完成（默认 5000 ms）；`clear` 丢弃未播数据并开启新段；`status()` 含 `queued_bytes`、`consumed_frames`、`missing_frames`、`last_error` 等 |
| `audio.reader(uri[, opts])` | 占 1 个媒体额度（不占音轨）；`buffer_bytes` 默认 8192（上限 64 KiB），`start_ms` 指定起始位置，HTTP/HTTPS 支持 `timeout_ms` 与 `headers` |
| `reader:read_into(...)` / `reader:read(...)` / `reader:read_all([max_bytes])` | `read_all` 读尽余流返回 `IPC_buffer, bytes`（默认上限 2 MiB，超限返 `no_memory`）；支持 `seek(ms)`、`info()`、`status()` |
| `audio.writer(path, opts)` | `opts` 须含 `input={sample_rate, ...}`；支持 `output={sample_rate?, channels?}`、`format`（`.wav`/`.aac` 自动推断）与 `bitrate` |
| `writer:write(buf_or_str[, bytes])` / `writer:finish()` | `write` 单次上限 16 KiB；`finish` 封包写头关文件并返回含 `path`、`bytes` 的状态表（`close()` 不隐式 `finish()`） |

`input`、`output`、`reader`、`player` 均支持 `require("wait").any(...)`。UI 持续运行时，逐帧 PCM 处理应放到独立 worker 或改用原生 `player`/`sampler`。

## 内存同步编解码与转换

所有同步对象均在调用 job 内执行，不打开文件/网络，不占媒体或音轨额度。支持格式由 `audio.info().capabilities.decoder_formats` 与 `encoder_formats` 查询。

```lua
local audio = require("audio")
local enc <close> = assert(audio.encoder({
    format = "opus",
    input = {sample_rate = 16000, channels = 1},
    application = "voip",
}))
local packets = assert(enc:encode(pcm))
local tail_packets = assert(enc:finish())
```

| API | 契约 |
| --- | --- |
| `audio.encoder(opts)` | `format` 为 `"aac"` 或 `"opus"`；`input` 必填（16-bit）；`output` 可选默认继承 `input`；支持 `bitrate`（`0..510000`），`"opus"` 另支持 `frame_ms`（`10`/`20`/`40`/`60`，默认 20）、`application`（`"voip"`/`"audio"`/`"lowdelay"`）、`complexity`（`0..10`）、`vbr`、`fec`、`dtx`（`dtx=true` 须配合 `"voip"` 且输出为 8000/12000/16000 Hz） |
| `encoder:encode(buf_or_str[, bytes])` / `finish()` | 消费全部输入并返回完整包数组，单次上限 16 KiB；`finish()` 补零完成尾帧；`info()` 含 `{format, input, output, bitrate, frame_ms?}`，`status()` 含 `{state, format, input_frames, padding_frames, bytes, packets, duration_ms, last_error}` |
| `audio.decoder(opts)` | `format` 为 `"aac"`/`"mp3"`/`"opus"`/`"pcm"`/`"g711a"`/`"g711u"`；非 aac/mp3 须提供 `input={sample_rate, channels}`；`output` 可选 |
| `decoder:decode_into(buf_or_str, out_buf[, bytes])` / `finish()` | 支持字符串或 `ipc.buffer` 输入，返回 `consumed_bytes, produced_bytes`；`finish()` 后传空串排空 pending 与重采样尾部；`info()` 含 `{format, input?, output}` |
| `audio.converter(opts)` | `input` 必填，`output` 默认继承 `input`；`convert_into(buf_or_str, out_buf[, bytes])` 单次上限 64 KiB，返回 `consumed_bytes, produced_bytes`；`info()` 含 `{input, output}` |
| `finish()` / `reset()` / `status()` | `finish()` 声明输入结束以排出尾部；`reset()` 清空内部状态以便复用；运行错误后仅可 `reset()` 或 `close()` |

## 分析与 PCM 工具

- **`audio.meter({sample_rate, channels=1, bits=16, window_size=sample_rate/50, hop_size=window_size})`**
  - `push(buf_or_str[, bytes])`：单次上限 64 KiB，滑窗满后每 `hop_size` 帧返回 `{rms, rms_db, peak, peak_db}`，否则 `false`（挂载到 `player` 时禁止手动调用）。
  - `last()` / `info()` / `reset()` / `close()`：`info()` 返回格式、`window_size` 与 `hop_size`。
- **`audio.spectrum({sample_rate, channels=1, bits=16, fft_size=512, hop_size=fft_size, bands=16, min_hz?, max_hz?})`**
  - 计算前对当前 FFT 窗自动去均值抑制直流泄漏，输出纯物理量（无平滑、无 `0..255` 量化）。
  - `push(buf_or_str[, bytes])`：单次上限 64 KiB，每 `hop_size` 帧返回 `{bands, peak_freq_hz, peak_db}`，其中 `bands` 为各频带 dBFS 浮点数数组，`peak_freq_hz` 与 `peak_db` 对应主峰 FFT bin；未就绪返回 `false`（挂载到 `player` 时禁止手动调用）。
  - `last()` / `info()` / `reset()` / `close()`：`info()` 含格式、FFT 配置与 `band_edges_hz`（长度 `bands + 1`，第 `i` 频带覆盖 `[band_edges_hz[i], band_edges_hz[i + 1])` Hz）。
- **`audio.pcm.{tone, gain, mix}`**：16-bit `ipc.buffer` 原地运算。`gain(buf, bytes_or_nil, gain[, end_gain])` 与 `mix(dst, src[, bytes[, gain=1]])` 增益 `0..8`；`tone(buf, bytes_or_nil, {freq_hz, sample_rate=16000, channels=1, bits=16, gain=0.5, wave="sine"|"square"|"triangle"|"noise", phase=0})` 返回续接 `phase`。

## 多声部样本播放 (`audio.sampler`)

`audio.sampler({sample_rate=16000, sample_budget_bytes=2097152, max_voices=6, attack_ms=0, release_ms=0, limit_threshold=0, gain=1})` 独占 1 条 APP 音轨，渲染单声道 16-bit 样本；`limit_threshold` 须 `< 1`，`gain` 范围 `0..2`。

- `load(id, buf_or_str[, bytes])`（上限 64 样本，启动前/运行中均可新增或原子替换同 `id` 样本）、`unload(id)`、`start()`、`trigger(id[, {gain=1, delay_ms=0, duration_ms=0, rate=1, loop=false}])` 返回 `voice` 句柄、`stop(voice)`、`clear()`、`set_gain(0..2)`、`info()` 返回 `{sample_rate, channels, bits, bytes_per_frame, max_voices, sample_budget_bytes}`、`status()` 返回 `{active_voices, loaded_samples, sample_bytes, sample_budget_bytes, render_max_us, rendered_blocks, last_error}`。

## 资源与错误

- 全局硬件控制无参或传 `nil` 读取、传值写入；无 codec 时仍注册所有软件能力，硬件构造与硬件控制返回 `nil, {code="not_available", message=...}`；池满返回 `busy`，内存或栈余量不足返回 `no_memory`，状态不符返回 `invalid_state`，非法参数抛 Lua 异常。

示例见 [examples](examples/)。
