# origin/master 合入 Rust migration 的核对记录

- 目标：`rust-migration-clean`，合并前 `a8feed4b`。
- 来源：`origin/master`，`50072775`；共同祖先 `9ba07d01`。
- 范围：171 个主干独有提交，其中 126 个非 merge 提交；预检 72 个冲突文件（28 content、44 modify/delete）。
- 下表逐项核对非 merge 提交。Merge 提交只聚合所列变更，不另计功能。
- “合入”指保留主干最终实现；不代表已逐项在真实硬件上验证。硬件及多板卡运行行为仍需设备测试。

## 架构和迁移边界

- Rust `claw-agent` / `claw-core` / `claw-api` / `claw-memory` / `claw-cabi` 继续拥有 Agent、Session、LLM 和记忆；旧 C core、manager、memory、cap_llm_config、cap_skill_mgr 不恢复。
- C event router、IM Gateway、Lua、硬件模块继续保留。新 IM catalog 是应用创建和持有的 opaque C 对象，只保存 UI/transport 元数据，查询真实 Rust Session。
- Skill activation/list/reload 使用 Rust tools。C `cap_skill_manage` 仅负责包的 publish/remove；之后显式执行 `skill_reload`，使 Rust catalog 快照更新。
- App 与 Skill 独立，DATA/SYSTEM App registry 与主干 launcher/store 保持一致。
- `openai_responses` 使用 Rust transport/SSE/retry；opaque reasoning 只在当前用户轮次的工具回合中重放，不写入通用 transcript。相同配置重绑定保留客户端状态，新配置重建后端。
- 最新主干没有内置 trial provider；固件只支持 `static` LLM endpoint。自定义 provider id 明确返回 `ESP_ERR_NOT_SUPPORTED`，不忽略用户配置。
- 不恢复旧 C memory mode 或 C loop 专用 Kconfig。Rust runtime 的 provider、manifest、Session 输入/中断机制仍是执行策略的来源。

## 提交核对

| 提交 | 主干改动 | 处理 |
| --- | --- | --- |
| `b79e0c46` | fix(flash-tool): increase WIFI status probe attempts from 3 to 10 | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `bb0640b7` | fix(cli): block transient cdc reads | 适配：保留 Rust Console，会话 ID 仍为数字；合入 CDC EAGAIN/EWOULDBLOCK 阻塞读取修复。 |
| `b2f34787` | feat(audio): add audio hub component | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1479b375` | feat(hw_registry): add claw_hw_registry core with test_app | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `a35a9cfb` | perf(event-router): prefer PSRAM for queues and rules | 合入：Router 队列及规则优先使用 PSRAM，并匹配相应释放 API。 |
| `f2d6baad` | refactor(core): unify conversation message delivery | 架构替代：使用 Rust Session actor 的串行输入和 cap_agent 路由；不恢复旧 C run/inbox/receipt 类型。 |
| `f5b8c71a` | feat(agent): add request-scoped skill policies | 后续撤销：request-scoped Skill policy 已由 31e83cd1 删除；不移植中间状态。 |
| `e178156f` | fix(skill): serialize registry reload and iteration | 适配：保留 C registry 迭代/重载锁，同时为 Rust adapter 保留只读 catalog/document 接口。 |
| `bf24b3bd` | fix(event-router): recover invalid rules from fallback | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1210d0be` | fix(event-router): make rule updates durable | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `9448f4ed` | feat(storage): add filesystem-independent space queries | 适配：空间 provider API 从旧 claw_core 路径移至 claw_utils，main 注册实际 DATA 后端。 |
| `e545a452` | test: confirm high-performance flash mode | 合入适用配置；旧 C runtime 自测的配置随已删除测试保持删除。 |
| `6199125c` | feat(memory): expose read-only session history API | 移植：Rust SessionHistory/SessionHistoryError、worker 查询及 C ABI；仅查询已提交记录，不占用 Session stream。 |
| `17b213c0` | fix(build): align mosaico integration APIs | 适配：保留 Rust/ESP-IDF 6.1 构建集成；不恢复被移除的旧 C core 接口。 |
| `ce7b6150` | feat(audio): add audio_playback | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `60c4663a` | fix(app_claw): gate system ui and video playback | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `89f2209d` | feat(auth): add trial authentication support | 后续替代：825619da 已移除内置 trial 实现；保留最终 static endpoint 设置，未安装的 provider 明确报错。 |
| `fe3cc696` | fix(lua): preserve nested owner tags and skill context | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `b11be033` | fix(skill): make register_skill LLM-visible and sync writes | 适配最终状态：C registry 采用持久化写入；发布/删除由窄 cap_skill_manage 提供，激活/重载归 Rust。 |
| `8499e708` | fix(event-router): recover rules during reload | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `233132e9` | fix(skill): rename work to launcher | 适配最终状态：独立 App registry 已接入，launcher 不再读取 Skill execution 元数据。 |
| `31e83cd1` | refactor(skill): remove request-scoped policies | 合入最终策略：不恢复 request-scoped policy；Rust ToolSet 和权限策略继续拥有工具可见性。 |
| `dc29b836` | fix(lua): update README for lua_audio | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `296f1248` | fix(ci): update example board configurations for P4X in build.yml | 适配：合入 P4/P4X 板卡分组，继续使用 Rust 分支要求的 ESP-IDF 6.1 镜像。 |
| `eaf4ad7f` | feat(camera): add capture device discovery | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `5676ba82` | feat(display): add RGB565 byte swap option | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `0fd6d972` | feat(display): move exit gestures to sessions | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `544af15a` | feat(lvgl): add explicit default font control | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `4cdddc90` | refactor(skills): move lab skills into app storage | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `02f63cd9` | fix(skill): allow legacy execution metadata | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `457ca782` | fix(automation): harden recovery fallback | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1e048db6` | feat(llm): add OpenAI Responses backend | 移植：claw-api 新增 Responses 后端、SSE、工具/图像/JSON 转换、usage、当前用户轮次内 opaque reasoning 重放；图像 inspect 同步支持。 |
| `1cfc037d` | feat: add security.md | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `82cd0aac` | feat(delay): add periodic task scheduling | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `0a8395dd` | feat(display): configure framebuffer count | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `da73be59` | feat(image): accelerate YUV conversion with PPA | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `0e2b5ec5` | feat(vision): add Vision Core detectors | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `3a36309b` | fix(scheduler): avoid persistence during startup | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `a2559a70` | fix(memory): avoid compaction during startup | 架构替代：Rust transcript 不在启动时做 LLM compaction，context provider 在运行时处理上下文压缩。 |
| `5e0318e6` | refactor(skill): limit registry scans to metadata | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `a6b8658b` | refactor(skill): make registry reload explicit | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `d9724173` | refactor(skill): derive management mode from storage | 合入：C registry 根据存储根判断 readonly/runtime，DATA 优先级和 SYSTEM 只读保持不变。 |
| `7c86bd41` | feat: update skill spec | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `54e44b30` | refactor(skill): simplify runtime management | 适配：采用最终 registry 元数据及 publish/remove；保留 Rust 所需的只读 adapter ABI，不恢复 C 激活工具。 |
| `e6d2a00e` | fix(skill): tolerate invalid skill definitions | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `60e302e4` | feat(adc): add optional channel config | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `0b5103f4` | refactor(app): separate launcher from skills | 适配：app_claw 初始化 DATA/SYSTEM App registry 并注册 UI 变更通知。 |
| `4f388612` | refactor(display): centralize touch input | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `3089a422` | fix(build): remove obsolete ext ram patch | 架构替代：旧 ESP-IDF patch 文件保持删除，使用分支已有的 ESP-IDF 6.1 集成。 |
| `35f29460` | feat(apps): add built-in app packages | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `c4214db2` | feat(files): add folder upload support | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `473d5b63` | refactor(display): replace legacy Lua display API | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `e7532b71` | refactor(display): optimize rendering and transfers | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `6fa40c80` | feat(config): add schema version reset | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `cdb26c6a` | feat(camera): make buffer count configurable | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `3cbe7c52` | refactor(image): streamline JPEG encoding | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `6c3ee7b6` | feat(apps): add modern display showcases | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `7fc983be` | feat(display): add frame metrics and optimize raster | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `e156a332` | feat(solar_system): add multitouch navigation | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `b6f69f15` | refactor(skills): bundle creator guidance | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `b0de1f3f` | feat(cap_boards): bundle board readme in skill | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `e2150178` | feat(neon_strike): add arcade sound effects | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `dd27e250` | refactor(skill): simplify registry CLI | 适配：保留 Rust Console 的 skill list/catalog/load/reload，文档明确它与 Rust skill_reload 的快照边界。 |
| `8f76c502` | fix(skill): scan skill documents case-insensitively | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `69e61ecc` | feat(display): add metric-aware DFN conversion | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1462ec54` | fix(system): reduce SNTP retry log noise | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `fe198ae1` | feat(app_claw): configure tool iteration limit | 不移植旧运行时开关：APP_CLAW_MAX_TOOL_ITERATIONS 属于已删除的 C loop；本分支继续采用 Rust Agent/Session 的执行和中断策略。 |
| `c4d5648f` | refactor(cli): simplify console commands | 适配：合入 ls/hwmap 和删除的独立平台命令，保留 Rust ask/ask_once/respond/session/auto 语义。 |
| `87528016` | fix(web): sync device configuration UI behavior | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `b387bcdf` | feat(search): add Bocha and explicit provider selection | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `93ce1b04` | feat(http): raise upload limit to 64 MiB | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `38e1629e` | fix(web): refresh stale config after device reboot | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `9354591b` | feat(web-chat): add persistent session management | 移植：保留新 UI 和 HTTP 会话接口；独立 IM catalog 对象只保存 transport 元数据，Rust 负责持久 Session、删除和 transcript。 |
| `c8abcc9f` | fix(mcpwm): correct PWM state transitions and cleanup | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1a5be7eb` | feat(simulator): support display-based Lua apps | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `7dd01ec4` | feat(lvgl): add image and interaction APIs for Lua apps | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `663b65dd` | feat(simulator): support display bitmap fonts | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `77aa3844` | feat(skills): support app package downloads | 适配：下载 Skill 迁到 cap_skill_manage；发布 Skill 后调用 Rust skill_reload，App 使用 publish_app。 |
| `9ae8ed3e` | refactor(lua): classify LEDC as a driver | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1d3318c2` | refactor(hw): unify resource ownership | 合入：硬件 registry/bridge 传入 app_claw 和 Lua，Rust 生命周期保持独立。 |
| `f69c313d` | refactor(imu): support board and external sensors | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `c1f99c97` | feat(ledc): expose current PWM information | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `88e70cbe` | refactor(hw): simplify resource key ownership | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `ba630dc3` | docs(lua): clarify module README requirements | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1b06dd8c` | fix(sim): sync Lua hardware mock APIs | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `8b75d2bd` | docs(lua): focus module READMEs on usage | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `55549d0a` | refactor(magnetometer): support board and external sensors | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `14e22ce5` | fix(sci): restore access through managed I2C buses | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `2d5238ab` | fix(environmental-sensor): restore BME690 and DHT access | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `9bc9208b` | refactor(board-manager): limit Lua API to queries | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `24500ea5` | fix(http): avoid writes for valueless query parameters | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `3fa3d216` | fix(lvgl): reclaim object records safely | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `6a3f3212` | fix(ir): use the native RMT copy encoder | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `067a88aa` | fix(board-manager): defer skipped device peripherals | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `971e391a` | refactor(cli): clarify hwmap column labels | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `134b5780` | build(lua): use Espressif Lua component | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `428d349e` | fix(storage): query space through the data backend | 适配：存储查询通过 claw_paths 的 DATA provider，Lua 不直接依赖 FATFS。 |
| `3c8942c2` | feat(apps): replace bundled demos with app store | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `15d02558` | fix(storage): support safe directory cleanup | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `d86c2845` | fix(web): correct MiniMax default base URLs | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `c620e901` | fix(web): autofill and lock WeChat endpoint URLs | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `1c1c98e8` | fix(web): disable LLM edits while loading config | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `e13ea00d` | fix(lua): align dependency declarations with master | 适配：保留 ESP-IDF 6.1/Rust 依赖修复，接入 master 的新 Lua/display/storage 依赖。 |
| `aa5fcb5d` | refactor(display): optimize rendering and DMA staging | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `825619da` | feat(provider): update provider structure | 适配：保留最终 endpoint 配置和独立 C endpoint/http 模块；C ABI 传递鉴权/超时/token/图像/推理设置。当前固件支持 static provider，不把自定义 provider 配置静默当作 static。 |
| `4eb3c673` | feat(audio): add polyphonic sample player | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `32e9c5e4` | feat(simulator): add audio playback and motion input | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `d87fa2bc` | feat(lua): add mqtt client module | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `d1f981f5` | fix(system_ui): defer launcher reload | 合入：保留 System UI 的延迟 reload，app_claw 的 listener 接到独立 App registry。 |
| `28dcfaff` | fix(display): constrain app exit gesture | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `db70f748` | feat(app_store): add responsive settings UI | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `34086c0c` | fix(wifi): avoid blocking startup on STA connection | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `2f470d14` | change(lvgl): share TTF data between fonts of the same file | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `c8c91f46` | feat(lua_module_builder): overlay module fs_image onto SYSTEM | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `07cd57e8` | feat(ir): rebuild the ir module on table-driven protocols | 适配：合入 table-driven IR，依赖改为 claw_utils；移除已不需要的 ir_learn 6.1 workaround。 |
| `b4ee430a` | feat(ir): replace IRext codesets with capture-based AC builtins | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `ddcef59e` | feat(ir): add IRext codesets for five more AC brands | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `e274b0c1` | fix(sim): include cstdlib for LVGL ThorVG on Emscripten 7 | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `ed431a96` | feat(board_manager): report display shape to Lua | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `005a7eb8` | feat(boards): declare round displays | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `ac85c33e` | feat(app_store): adapt layout to display shape | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `fe3a931c` | feat(font_subset): merge LVGL and FontAwesome icons into system font | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `e7d2e4a0` | feat(lua_module_lvgl): expose icon glyphs as lvgl.SYMBOL | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `d9b810e7` | fix(lua_module_lvgl): place widgets from top-left when x/y are set | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `60c8a9ac` | feat(app_store): use system font icons | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |
| `476edf49` | fix(lua_module_lvgl): support text_align style option | 合入：保留主干最终的硬件、Lua、App、UI、构建资源或文档实现，无需在 Rust 领域层重复实现。 |

## 验证

- `agent-framework/update-public-api-snapshots.sh` 更新并审阅新公开 API；`check.sh` 比对通过。
- `agent-framework/harness.sh`：88 条命令全部成功，192 个测试目标合计 923 次测试通过（包含 feature 矩阵的重复执行），涵盖 fmt、clippy、check 和 test。
- 四目标 Rust 静态库全部重建；`build-idf-staticlib.sh --check` 逐字节一致性校验通过。
- 导出 ESP-IDF 6.1、生成 `esp32_S3_DevKitC_1` 配置后，`application/edge_agent` 的 `idf.py build` 通过。
- `claw_skill/test_apps/skill_runtime_test` 的 ESP32-S3 测试固件构建通过；未烧录执行。
- 前端 `pnpm build`、`pnpm typecheck` 通过。
- 文档 `pnpm run check:doc-lines`、`pnpm run build` 通过，双语对齐无错误或警告。
- 三组 host C 测试均在 AddressSanitizer/UndefinedBehaviorSanitizer 下通过：IM catalog 的持久化/分页/RPC/写失败恢复、endpoint/HTTP 的所有权/鉴权/取消/期限、Responses 图像与未完成响应错误。
- 初次完整 Rust 矩阵因本机磁盘耗尽中断；清理生成的 debug 缓存，并以 `CARGO_PROFILE_DEV_DEBUG=0 CARGO_PROFILE_TEST_DEBUG=0 CARGO_INCREMENTAL=0` 完整重跑后通过，测试范围未缩减。
- HTTP send acknowledgement 使用真实 Rust `session_id`；不把 Session ID 伪装成旧 C `run_id`。不支持的 LLM provider/backend/auth 在持久化设置前拒绝。
- 未执行烧录、真实 LLM 请求或远端推送；其他板卡的硬件运行行为仍需设备测试。
