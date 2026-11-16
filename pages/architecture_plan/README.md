# EventRouter 精简方案

这是 **已完成六阶段代码实施的精简方案**。`../architecture/` 同步描述当前固件；本目录集中展示 EventRouter 改造后的数据流与边界。主机测试、Rust 检查和固件构建已通过，尚无实机性能提升数据。

## 实施进度

| 阶段 | 交付 | 状态与验收 |
| --- | --- | --- |
| 1 | Router 可挂起执行状态机 | 已实现；真实完成回填活动槽，取消保留任务所有权 |
| 2 | IM 内置有界异步发送、原生 im_send | 已实现；容量/复制/停止/lease/早到完成测试通过 |
| 3 | 非阻塞 Agent C ABI / host 提交、原生 agent_input | 已实现；接纳、回复目标、Rust 容量和 actor 退出回收测试通过 |
| 4 | 原生默认规则、编译原生标量模板、显式迁移 | 已实现；普通文本往返转发 Lua Job 3 → 0；既有 DATA 不自动修改 |
| 5 | 按可信 key 并发与资源额度 | 已实现；同 Session 保序、跨 Session 推进、字节饱和和取消测试通过 |
| 6 | 规则 revision、快照限额、停止时事务排空 | 已实现；旧版本冲突、快照滞留、rename 失败和在途写停止测试通过 |

复查补强：原生动作按实际完成时刻判定自身超时；超时后仍等真实回调再释放，`fail_open` 不延长事件期限。Agent 每次事件回调后重新检查接纳回执，覆盖回调内再次提交和删除 Session；取消回调在锁外执行，已取消请求不进入 Rust，终止性流错误先关闭输入入口。消息、规则快照和 IM 请求先释放内存再归还额度。主机回归覆盖这些竞态、停止超时和最终排空。

核心路径：

```text
IM / Scheduler / Lua 事件 → Router → agent_host → Rust Session / Agent
                                → IM Gateway 内置发送队列 → 平台
                                → Lua Runtime 现有 Job 队列

Agent 输出 → agent_host → Router → IM Gateway
```

应用仍负责对象装配与跨模块回调；图中略去薄回调，只表示它不增加队列、任务或数据副本。源码职责与运行时执行边界分别在视图中展示。

## 为什么需要精简

重构前默认规则让“处理中”回复、Agent 输入和最终 IM 输出分别执行一个转发 Lua 脚本；脚本通常只调用一次 typed API。每个 Job 会读取脚本、创建 VM、转换参数并清理 VM。旧 Router 还在同一个 worker 内等待 Job 结束，后面的事件因此排队。

本方案把这些动作变成固定的原生调用。普通文本的一次完整往返，保留一次“处理中”和一次最终回复时，已实现 **3 个转发 Lua Job → 0 个**（新默认规则或显式迁移后的规则）。Agent 自己调用的 Lua 工具、用户脚本与 `/session` 脚本不计入这个数。

代码依据：

- 默认动作：[router_rules.json](../../application/edge_agent/fatfs_image/system/.recovery/router_rules/router_rules.json)
- 可挂起执行的 Router：[claw_event_router.c](../../components/lua_modules/lua_module_router/src/claw_event_router.c)
- 每次执行创建和关闭 VM：[claw_lua_vm.c](../../components/runtime/claw_lua_runtime/src/claw_lua_vm.c)
- Agent 同步 ABI 的 `block_on`：[runtime.rs](../../agent-framework/crates/claw-cabi/src/runtime.rs)
- 已有 Rust 命令通道和接纳确认：[control.rs](../../agent-framework/crates/claw-core/src/session/control.rs)、[actor.rs](../../agent-framework/crates/claw-core/src/session/actor.rs)

## 收敛后的职责

| 部分 | 方案 | 实际减少的开销 |
| --- | --- | --- |
| 应用桥接 / 动作适配 | 应用注入固定函数表，适配器只是薄函数 | 不新增中转队列、任务或消息包；普通 C 函数调用本身不是主要瓶颈 |
| Router | 一个对象、一个协调循环；准入、匹配、动作游标、完成位、计数都是内部状态 | 不给预算、诊断、完成通知各建执行服务 |
| Agent 输入 | 改造非阻塞 C ABI，复用现有 Rust mailbox；不新建 C 提交队列 | 省去前置转发排队与任务切换 |
| IM 发送 | 阻塞网络由 Gateway 内置的有界队列和初始单 worker 执行 | 保留必要的阻塞隔离；不另设外部 dispatcher |
| Lua | 真正需要编程时才创建 Job；typed API 直接调用对应服务 | 普通转发省去 VM；明确服务调用不必再绕 Router |
| 规则和模板 | 加载时校验/编译；原生动作从结构化字段读取 | 减少每条消息的通用 JSON 构造、序列化和再解析 |
| 规则落盘 | 在管理调用方任务执行同步事务，使用独立更新锁 | 不新增存储 worker / 队列；I/O 不持 Router 运行锁 |
| 消息正文 | 入站接管一个有上限的不可变消息对象，内部引用复用 | 减少跨层复制；C ABI、Lua 或 SDK 边界仍可能需要复制 |

**Agent 接入已使用非阻塞 begin/poll/cancel。** `agent_host_session_input_async()` 先登记回复目标，再向现有 Rust mailbox 提交一个 interrupt + append 或 respond 命令；现有流处理线程轮询接纳回执，不新增 C 队列或 worker。旧同步接口继续可用，同一 Session 的异步接纳未完成时不能越序提交。

Rust 控制通道仍为 `unbounded`，保证 close/control 不受输入饱和影响；每个 actor 的新旧输入共用 128 条 / 4 MiB 文本额度，permit 一直保留到消费、拒绝或清空。C ABI 另限制 32 个接纳回执 / 256 KiB 文本；这些额度不涵盖整个 Agent 的历史、媒体或输出流内存。

## 保留的行为边界

1. **业务决策仍在 Router。** 保留有序字段/文本匹配、`consume_on_match`、`fail_open`、`drop`、`emit_event` 与旧脚本兼容。新增固定 `agent_input`、`im_send`；不建立通用业务 RPC registry。规则预编译不改变 JSON 类型、缺失字段报错和原有匹配语义。
2. **只在等待实际异步操作时挂起。** 一次事件内部顺序执行；默认启用四个活动槽，可配置为一个以恢复全局串行。同 Session 或 channel/chat 排序，跨 key 公平推进；慢动作仍占自身 key，但不占 Router 协调任务。一个事件只选一个排序域，跨目标的发送顺序由服务 owner 负责。
3. **一次排队不代表全链路只有一个队列。** Router 入站、Rust mailbox、IM 网络 worker、Lua Job 分别是实际执行边界；每个动作只进入其目标服务。完成结果回填预留活动槽并唤醒原循环，不再转成普通业务事件。Agent 后续输出属于新的业务事件。
4. **额度与生命周期保留。** 在复制前预留条数/字节；每个已接受动作自带完成记录，服务遵守恰好一次完成契约，拒绝不转移回调所有权；执行槽保留至真实完成，覆盖同步早到回调和取消竞态。对象内部记录预算和有界诊断，无需独立服务。正文从借用回调转成自有存储时复制；内部尽量复用引用，不承诺全链路零复制。
5. **接纳与完成分开。** `agent_input` 终态为 actor 接受或拒绝输入，不等待 LLM；`im_send` 终态为后端调用返回；`run_script` 终态为实际 Job 退出。取消 Router 动作不隐式撤销已接受的 Agent turn，也不回滚外部副作用。
6. **取消直接操作有界状态。** 控制路径短锁设置标志并唤醒，不进入普通事件 FIFO，也不等待更新锁或文件 I/O。SDK/VM 真正返回前保留消息、lease、执行槽和 key。停止超时保持 Draining；所有调用方和在途管理事务退出后才删除依赖。
7. **管理操作不占消息处理循环。** 规则修改使用单写入锁，新增 replace API 检查 expected_revision；旧 CRUD/reload 保留兼容语义。编译、容量预留和 fsync 在调用任务执行，磁盘成功后短锁交换快照。应用应从管理任务调用写接口；兼容的结果回调仍可重入 CRUD，但其中的同步 I/O 会占用协调循环。事务随调用任务存活至真实完成，不能强删该任务。
8. **规则快照时点不变。** 事件开始处理时取得 revision，排队事件可使用后续更新；活动事件保留旧快照，旧快照也计入预算。保持 DATA 单文档、.new/.bak、缺失恢复与显式迁移；不静默覆盖用户规则或损坏文件。
9. **会话状态有明确 owner。** IM 管 channel/chat 绑定与待输入 request_id；agent_host 管 Session 流及 turn 回复目标；Rust 管实际推理。已有会话走缓存，首次创建/恢复可能有 I/O。这些职责可以在图上折叠，不能删除它们的关联信息。

## 可进一步缩短，但会改变行为的选项

- **最终输出直接回 IM。** 如果产品明确规定 Agent 输出始终原路返回，可由应用注入回调把 agent_host 输出直接交给 IM，省一次 Router 入队与匹配。这会失去现有输出规则的过滤、改写、分发能力；本方案仍保留输出路由。
- **取消前置“处理中”消息，或移到输入接纳后。** 当前顺序先等 IM 后端返回，才提交 Agent。改变顺序可缩短开始推理的等待，关闭提示还可减少一次外部请求；这属于显式产品配置变化，不能把它计作同语义 Router 性能提升。
- **Agent 进度事件按需发布。** 当前桥接会转换多种生命周期、工具和 usage 事件。可在明确订阅契约后减少无消费者事件的构造；需覆盖通配规则、规则更新时点和观察者，不能仅按当前默认规则静默丢弃。

## 运行与视图

环境：Node.js 24.x、pnpm 11.5.0、LikeC4 1.60.0。

```bash
cd pages/architecture_plan
corepack pnpm install --frozen-lockfile
corepack pnpm validate
corepack pnpm format:check
corepack pnpm build
corepack pnpm dev
```

开发地址为 `http://127.0.0.1:5176`，与现有架构的 5175 分开。`corepack pnpm preview` 查看静态构建，地址以日志为准。

| 视图 | 内容 |
| --- | --- |
| `index` | 简化后的运行主链路 |
| `ownership` | 源码归属与应用装配 |
| `router_pipeline` | 同一 Router 对象内的四个职责 |
| `execution_channels` | 实际异步执行边界 |
| `im_input` | IM 规则直接提交 Agent |
| `agent_output` | Agent 输出规则直接发送 IM |
| `scheduled_flow` | 需要脚本时才使用 Lua |
| `rule_update` | 管理调用任务同步提交规则 |
| `cancellation` | 取消标志、完成位与排空 |
| `storage` | 配置更新与消息路径分离 |

琥珀色表示改造范围，青色表示内部队列，蓝/绿/靛色表示既有实现基础；节点 `metadata.status` 标为 existing / implemented。包含关系表示源码归属或逻辑存储，不表示任务。组件只定义一次；`metadata.source` 指向存在的仓库相对路径，所有源码锚点均对应已存在的文件。

## 已完成的改造与实机验收

1. **消除转发 Lua。** 增加固定原生动作、IM 内置异步发送和 Agent 非阻塞提交；完成以前保留必要的阻塞隔离。新种子改为原生动作，既有规则显式迁移，普通往返 3 个转发 Job 降为 0，原有业务顺序保持。
2. **减少转换和复制。** 预编译动作、结构化字段访问、消息所有权和真实执行边界配额；复用 Rust / Lua 现有执行器。保留旧脚本输入契约。
3. **消除跨会话等待。** Router 状态机挂起当前 key，推进其他 key；主机测试覆盖同 key 顺序、服务饱和、同步早到回调和取消竞态。
4. **简化管理路径。** 调用方事务、独立更新锁、版本快照和有界计数；验证磁盘写/rename 失败、旧版本冲突、快照滞留及停止时在途更新。

测量同板、同规则语义的 VM 创建数、分配次数、复制字节数、队列等待、动作服务时间、端到端 p50/p95/p99、内部 RAM/PSRAM 低水位与栈余量。LLM 与网络耗时单独记录；默认前置提示的请求次数和顺序保持一致。

已完成 Router / Agent host / IM 的 ASan/UBSan 主机测试、旧迁移工具 10 项回归、Rust `check.sh` / `harness.sh` / API 快照更新、四个芯片目标预编译库更新，以及 ESP32-S3 `idf.py build`。两套 LikeC4 均通过 validate/build；中英文文档通过行对齐和构建。尚未刷机，端到端延迟、CPU 和内存收益须在相同板卡与网络条件下实测。

## 迁移与回退

新恢复种子已使用原生动作，但不会覆盖设备 DATA。对已导出的规则执行：

```bash
python3 tools/router_native_migration.py /path/to/export/router_rules/router_rules.json \
  --system-root /path/to/export/system --output /tmp/router-native-review
```

工具复用固件解析器，核对两份实际转发脚本，只转换确定的原生等价调用；显式脚本 timeout、自定义脚本及 `/session` 保留。输出 `router_rules.json`、`router_rules.original.json` 和 manifest，源文件不变。使用 `router.snapshot()` 获取当前版本，再通过 `router.replace(candidate, snapshot.revision)` 应用审阅后的候选；回退同样使用保存的原文和最新 revision。revision 属于当前实例，重启后重新读取。

原生默认链路不构造通用 event JSON；文字字段直接借用，混合模板按实际长度分配。需要 payload/vars/typed JSON 或 Lua args 时仍使用兼容路径。IM 初始仍只有一个异步发送 worker，阻塞网络没有消失；前置“处理中”回复及其顺序也保留，不能将它们算作本次减少的外部请求。
