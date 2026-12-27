# 音频原生实现

`lua_module_audio` 只注册 `audio`，与 `audio_service` 共享同一个媒体准入上下文。模块发现只返回 `audio`。

## 所有权与并发

应用组合根创建 `audio_service`，通过模块描述符注入 runtime。该对象管理 `reader` / `player` 的媒体实例准入；`CONFIG_AUDIO_PLAYBACK_MAX_INSTANCES` 默认 2，允许 1..4。删除仍有媒体实例的 owner 返回 `invalid_state` 并保留对象。

每个 Lua 资源 userdata 绑定 guard；close 与 job 清理共用幂等释放路径。实例状态不得跨 job 共享（`meter` 与 `spectrum` 复用统一 `audio_tap` 引用计数与互斥锁原语，支持挂载到 `player` 后并发只读访问 `last`/`info`/`reset`）。`open_input` 独占采集订阅者；`open_output`、`player`、`sampler` 各自拥有一条 APP 音轨。音轨与采集池配置见 [audio_hub 原生文档](../../../media/audio_hub/src/native.md)。

`audio_output.c` 的输出实现被 `open_output`、`player`、`sampler` 复用，各实例独占转换器、工作区、软件增益及尾部 offset。可取消等待使用既有 wait/waker；同一源在 wait 集合中重复出现时，由绑定计数管理 waker 引用。注销硬件回调后才能释放回调上下文。

`reader` 与 `player` 共用 `audio_playback` 单 Actor 管线；`reader` 的非阻塞写回调向有界 ring 写入（满时返回超时由 Actor 短暂让出并保持可中断），`close` 通过 `audio_playback_delete` 同步 join 媒体 Actor 后再释放 ring 与额度。

`player` 直接把 PCM 写入 `audio_output_try_write`，在写入字节推送挂载的 `audio_tap`，并通过 `drain` / `reset_sink` / `event` 回调由 `audio_playback` Actor 统一驱动排空、循环重开、原位/重开 seek 与事件发布；事件队列容量 8，满时丢最旧项，终态 `wait` 依据持久状态唤醒。

`sampler` 拥有 4 KiB、优先级 9 的渲染任务，使用 Q16 相位、宽位累加、包络及饱和输出。运行期在统一 `lock` 保护下支持动态新增/替换（停止引用旧样本的活跃声部并在锁外释放内存）与卸载，默认预算 2 MiB、默认 6 声部，上限 16；voice 带所属对象和递增序列。

## 编解码与转换

`decoder`、`encoder`、`writer`、`meter` 与 `spectrum` 都在调用 job 内同步处理，不占媒体实例额度。AAC/Opus 编码与部分解码调用栈开销较大；应用启用音频时将 Lua job 栈最低设为 `LUA_AUDIO_TASK_STACK_BYTES=48 KiB`，调用 codec 前检查至少 40 KiB 当前余量。不足时返回 `no_memory`，不进入依赖库。WAV 文件写入不需要该 codec 栈余量。

`decoder` 支持构建启用的 AAC、MP3、Opus、PCM、G711A/U。编码 pending 上限 8192 B，解码帧上限 23040 B，覆盖 48 kHz 双声道 16 bit、120 ms Opus。AAC 外层校验单 `raw_data_block` 的 ADTS 帧，MP3 支持任意切片流输入；Opus 按完整包接收。PCM/G711 的不完整源帧保留到后续输入，finish 时仍不完整则报错。

`encoder` 单次输入上限 16 KiB，编码 PCM 帧与输出包各不超过 16 KiB；不满帧暂存，finish 排转换尾部并只补齐最后编码帧。Lua 返回包数组发生分配异常时，编码核心保留 `failed` 状态，禁止重试已消费的输入。`writer` 在打开目标文件前先完成 codec 验证与分配；finish 检查尾包、容器头、fflush 与 fclose 的结果，close 不隐式 finish。

重采样按固定 20 ms 源帧块处理，调用方切片不改变结果。finish 对最后不足块零扩展，仅返回有限源长度对应的目标帧数，不增加输入计数。跨 48 kHz 的单级转换因内存或后端能力失败时，可组合两级既有 rate converter；两级均计算输出上限，失败时一起回滚。转换输出为借用内存，下一次 process/finish 或销毁后失效。

输出短写始终保存 offset；`drain` 排完转换尾部，并等待 mixer ring 与 codec 在途调用都完成（该屏障不代表硬件 DMA 或声学播放完成）。`clear` 丢 pending 并开启新段，旧代次的等待不得继续操作新段。

## 内存与构建

对齐工作区优先使用 PSRAM，分配失败回退普通 8 bit 堆。普通 Lua 表与受预算管理的 IPC buffer 由 runtime 分配器管理；启用 PSRAM 时同样优先使用外部 RAM。codec、DSP、媒体任务及部分原生缓冲不全部纳入 VM 预算，必须单独测量峰值、连续块和逐任务栈余量。

`meter` 与 `spectrum` 构造时预分配单份工作区；`spectrum` 最大 FFT 为 1024，共享 FFT 旋转表仅初始化一次且不释放，计算时对当前窗减均值抑制直流泄漏，无需第二份滤波缓冲。结果表参与正常 Lua GC，应在实际 UI/音频并发中测量其成本。

无 codec 构建选择 `audio_endpoints_unavailable.c`，仍注册所有软件入口；硬件构造返回 `not_available`。固件集成与板卡测试用法见 [测试应用](../test_apps/audio_test/README.md)。
