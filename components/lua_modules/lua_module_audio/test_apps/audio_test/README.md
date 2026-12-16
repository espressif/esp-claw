# 音频模块测试

本测试应用覆盖 `lua_module_audio`、`audio_hub` 与 `audio_playback` 的单元测试和端到端测试。默认使用按音频时长运行的模拟 codec；硬件模式使用 Board Manager 中的 `audio_dac` 和 `audio_adc`。

## 测试分组

在 Unity 串口菜单中输入：

| 输入 | 用途 |
| --- | --- |
| `*` | 运行全部测试；推荐用于默认模拟 codec 模式 |
| `[pcm]` | PCM 工具、短读/短写、offset、统一 wait 与端点所有权 |
| `[analysis]` | `meter`/`spectrum` 的幅度、频带、直流抑制、滑动窗口和 reset |
| `[decode]` | 媒体 decoder 的有界读取、完整 EOF 和背压关闭 |
| `[stream_decode]` | AAC/Opus/PCM/G711 的消费量、格式转换、小输出缓冲与截断尾部，包含参数矩阵、120 ms Opus 包和双声道 G711 |
| `[encoding]` | AAC/Opus 包边界、补尾、reset、参数矩阵和低栈提前拒绝 |
| `[files]` | WAV/AAC 文件完成、短写及 seek/flush/close 故障传播 |
| `[allocation]` | 遍历受保护调用线程的原生分配失败和 Lua 分配器 OOM，检查所有者回滚与后续重开 |
| `[software]` | 单模块 audio 注册、重复加载与 API 契约；不依赖硬件的软件 API，也用于无 codec 配置 |
| `[player]` / `[sample]` | 原生播放器的切歌/循环/停止/暂停态 seek 与状态事件，以及样本音效与共用 sink |
| `[teardown]` | 原生调用阻塞时保留 runtime/硬件所有者，返回后重试清理 |
| `[production]` | 公开 `decoder -> spectrum -> output` 端到端链路与常规表 GC |
| `[display_error]` | LCD 发送失败后传播错误、关闭并重开恢复，要求真实显示夹具 |

部分输入功能测试要求模拟字节序列；真实 codec 模式按组选择，不能将模拟输入断言直接用于麦克风数据。无 codec 配置使用未生成板代码的独立工作树，关闭 `AUDIO_TEST_BOARD_CODEC`、`AUDIO_TEST_DISPLAY` 与板级 codec 外设能力后构建；运行 `[software]`，验证硬件构造返回 `not_available` 且软件 codec/分析功能仍注册。

## 构建与硬件运行

使用已配置的 ESP-IDF 环境及相应目标的构建目录。真实 codec 模式需要先为本测试应用生成板级代码。例如，在本目录为 BOX-3 生成配置：

```sh
idf.py -B build_esp32s3_box3 bmgr -c ../../../../../application/edge_agent/boards -b esp_box_3
idf.py -B build_esp32s3_box3 -D SDKCONFIG="$PWD/build_esp32s3_box3/sdkconfig" menuconfig
idf.py -B build_esp32s3_box3 build
idf.py -B build_esp32s3_box3 -p <PORT> -b 1152000 flash monitor
```

在 `Audio test fixture` 中启用 `AUDIO_TEST_BOARD_CODEC`，输出音量默认为 20%。板级外设能力需与生成的 `components/gen_bmgr_codes/board_manager.defaults` 一致；复用旧模拟配置时，需要同步这些板级选项。不要将其他开发板直接当作 BOX-3 使用。

启用 `AUDIO_TEST_DISPLAY` 进行 `[display_error]` 测试时，请使用 `partitions_ui.csv` 与匹配的 Flash 大小配置。测试固件使用独立测试分区表，并会清空测试存储分区；烧录前请先备份需要保留的 Flash 内容。
