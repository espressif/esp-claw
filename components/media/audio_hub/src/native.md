# audio_hub 原生接口

`audio_hub` 管理共享 codec；mixer 与 capture 的实例寿命由组合根控制。停止 hub 前，调用方必须先停止生产者、关闭音轨和订阅者，并等待其他使用这些句柄的任务退出。关闭后调用方立即清空句柄，不允许将旧槽位指针用于新会话。

## 资源池与锁

SYSTEM 音轨和订阅者各一个；APP 容量分别由 `CONFIG_AUDIO_MIXER_APP_TRACK_NUM` 和 `CONFIG_AUDIO_CAPTURE_APP_SUB_NUM` 配置，默认各 3，范围 1..8。mixer 的 ring 与处理缓冲在启动时分配，capture 的 ring 和转换器仅在订阅时分配；PCM 存储优先使用 PSRAM，失败时回退内部 RAM。

音轨、订阅者的用量统计包含尚未完成关闭的槽位。capture 的状态为 FREE、RESERVED、OPEN、CLOSING；转换器在 hub 锁外创建和释放，释放完成前槽位不可复用。锁顺序为实例锁后 IO 锁，读写不得反向取得实例锁。阻塞读写记录会话代次，stop 或槽位重开后旧操作结束，不继续访问新会话数据。

## 输出

写入使用 mixer 原生格式，且必须按完整 PCM 帧对齐。`audio_mixer_track_try_write` 立即返回可接受字节数；旧 `write` 最多等待 500 ms。软件增益为 0..2，按一个处理块斜坡变化；SYSTEM 对全部 APP 音轨执行 ducking。配置的 full/ducked gain 表示线性幅度，调用混音库时转换为其平方权重所需的参数。

space 回调在音轨 IO 锁内执行，只允许通知等待者，禁止重入 mixer。注销回调与 close 同步于回调执行，返回后可释放其上下文。

status 的 queued_bytes 表示 ring 内数据，in_flight_bytes 表示已经被 mixer 取出、codec 写入尚未返回的数据。last_error 为本代次的混音或 codec 写入错误；stop 开启新代次并清除错误。

flush 要求生产者已经停止写入，最长等待 5 秒；仅在 ring 和在途数据均为空、且没有提交错误时成功。并发 stop/close 使旧 flush 返回 invalid_state。此屏障保证提交给 codec，不保证 DMA 或声学输出完成。关闭单条轨道等待其在途 codec 调用退出，但不关闭共用 codec。

## 输入

订阅者可独立指定格式与 ring_frames，零值继承 hub 配置。采集转换顺序为采样率、声道、位深。读出和溢出丢弃均保持完整 PCM 帧；慢消费者丢新数据，dropped_bytes 继续累积，溢出日志每订阅者每秒最多一条。

ready 回调只允许通知等待者，不得重入 capture；close 返回后不会再调用原上下文。每个订阅者自行管理读取任务，跨 job 的共享缓冲由上层协议保证所有权。

每次 codec 读取前固定订阅者集合与代次，读取结果只投递给仍处于同一 OPEN 会话的订阅者。读取或转换失败后保留首个终态错误，并通知等待者；已有有效 PCM 可先读尽，通过 `audio_capture_sub_get_error` 取得错误。失败订阅者不再接收新数据，关闭并重新订阅后清除错误。
