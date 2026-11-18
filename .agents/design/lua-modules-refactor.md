# ESP Claw Lua 模块统一接口重构方案

本方案定义一次破坏性架构迁移：彻底删除 `components/claw_capabilities/`、`components/claw_modules/claw_cap/` 和 capability 注册、发现、分发、配置协议。设备业务和 Agent 会话操作统一由 Lua modules 暴露；Agent 的模型工具直接调用独立 Lua runtime。

本文中的目录、类型和接口是实施目标。实现完成前，不将它们写入面向用户的现行 API 文档。各阶段可作为独立提交，但迁移分支只有满足最终验收条件后才能发布；不保留旧 capability 兼容层。

## 1 范围和架构决策

- Lua module 是业务 API 的唯一脚本接口。调用采用 `require("http").request(options)`，不提供 `capability.call`、`module.call(name, json)` 或另一套通用业务 RPC 注册表。
- 原生服务拥有连接、会话、队列和持久状态。Lua VM 退出不销毁这些服务；应用负责创建、启动、停止和删除它们。
- Lua runtime 只负责模块加载、执行上下文、VM、任务、结果和资源回收，不了解 Agent、IM、scheduler 或 router 的业务语义。
- Lua Tools 是 Rust `claw-tool` 的具体实现，负责把模型调用转换成 runtime 请求。保留现有 Rust Tool、ToolSet 和工具权限机制，删除固件的第二套 capability registry。
- Rust AgentSystem 的推理循环、memory、skills、subagent 调度继续由原框架拥有。本轮将固件 `cap_agent` 的会话控制接口迁入 Lua；框架自己的 `conversation_end`、skill 和 subagent 工具不属于 `components/claw_capabilities/`，不重写为 Lua。
- 原生组件内部使用明确的 C/Rust API。统一 Lua 暴露面不要求 Web UI、驱动或服务之间的每次调用都创建 VM。
- 只有确实需要独立生命周期或多个原生调用方的实现才拆成服务组件。HTTP、搜索等模块私有实现保留在模块 `src/` 内，不为每个旧 `cap_*` 创建一个空壳服务。

```mermaid
flowchart TD
    A[AgentSystem] --> T[Lua Tools]
    R[Event Router] --> Q[路由脚本提交]
    T --> L[Lua Runtime]
    Q --> L
    L --> M[Lua Modules]
    M --> S[原生服务和驱动]
    M --> AS[Agent 接入服务]
    AS --> A
    AS --> E[应用事件桥]
    S --> E
    E --> R
```

箭头表示执行关系。构建依赖按第 3 节约束，不能因为执行链形成闭环而让组件互相 `REQUIRES`。

## 2 目标目录和现有组件去向

下列目录树保留初始迁移方案，作为历史记录；后续实现归属收敛与职责目录划分以 [implementation-ownership.md](implementation-ownership.md) 和 [design.md](../design.md) 为准。路径相对仓库根目录。

```text
components/
├── claw_modules/
│   ├── claw_lua_runtime/                 # 从 cap_lua 提取
│   │   ├── include/claw_lua_runtime.h    # 调用方使用，不依赖 lua.h
│   │   ├── include/claw_lua_module.h     # 模块绑定使用，含 lua_State
│   │   ├── src/claw_lua_runtime.c        # 实例生命周期
│   │   ├── src/claw_lua_vm.c             # VM、限额、加载、结果转换
│   │   ├── src/claw_lua_jobs.c           # 队列、任务、取消、状态
│   │   └── test_apps/
│   ├── claw_agent_service/              # 会话操作、输出接收、回复路由
│   │   ├── include/claw_agent_service.h
│   │   └── src/                         # service、session、stream 职责拆分
│   ├── claw_im_gateway/                 # 保留，去掉 capability 注册/状态查询
│   ├── claw_im_session/                 # 保留，管理 chat 到 session 的绑定
│   ├── claw_im_platform/                # 原 cap_im_platform 和 cap_im_local
│   │   ├── include/                     # 平台配置、实例和生命周期 API
│   │   └── src/                         # qq、feishu、telegram、wechat、local
│   ├── claw_scheduler/                  # 原 cap_scheduler 的常驻调度服务
│   ├── claw_time_sync/                  # 原 cap_system 的时间同步服务
│   ├── claw_mcp_server/                 # 原 cap_mcp_server，HTTP/MCP 服务
│   ├── claw_event_router/               # 保留，移除业务 capability 分发
│   ├── claw_skill/                      # 保留，移除 cap_groups 元数据/API
│   └── claw_utils/                      # paths、task、通用执行上下文类型
├── lua_modules/
│   ├── lua_module_runtime/              # context、已启用模块和文档索引
│   ├── lua_module_agent/                # Agent 会话 API
│   ├── lua_module_im/                   # 消息发送和 chat 会话选择
│   ├── lua_module_http/                 # HTTP 请求/下载，私有原生后端
│   ├── lua_module_web_search/           # 搜索，私有 provider/凭据状态
│   ├── lua_module_llm_inspect/          # 图片理解，私有推理客户端
│   ├── lua_module_mcp/                  # MCP client 和发现
│   ├── lua_module_mcp_server/           # 脚本导出和服务控制
│   ├── lua_module_router/               # 路由规则管理
│   ├── lua_module_scheduler/            # 调度管理
│   ├── lua_module_cli/                  # 已允许的控制台命令执行
│   ├── lua_module_app/                  # App registry 操作，独立于 Skills
│   ├── lua_module_storage/              # 补齐原 cap_files 功能
│   ├── lua_module_system/               # 补齐系统信息和重启
│   ├── lua_module_board_manager/        # 接管 board_hardware_info skill
│   └── ...                             # 现有驱动、event_publisher 等
└── common/
    ├── app_claw/
    │   ├── app_claw.c                   # 应用实例和启动/停止顺序
    │   ├── app_services.c               # 明确创建服务，不建立通用 registry
    │   ├── app_event_bridge.c           # IM/Agent 事件转换和路由关联
    │   ├── app_lua_modules.c            # 给 runtime 注册模块并注入服务句柄
    │   ├── app_claw_cli.c               # 诊断入口
    │   └── scripts/                    # 内置路由脚本的构建源
    ├── lua_module_builder/             # 模块文档、库、测试、board skill 生成
    └── skill_builder/

agent-framework/crates/claw-cabi/
├── include/claw_agent.h                 # 配置中注入 Lua runtime 句柄
└── src/
    ├── lua_tools.rs                     # 直接实现固定 Lua 工具组
    ├── lua_abi.rs                       # Lua runtime C ABI
    └── runtime.rs                      # 直接构建 Lua 工具组

application/edge_agent/tools/migrations/
└── migrate_lua_modules.py               # 离线预检和一次性数据转换
```

每个 Lua module 保持现有规范：`README.md`、`CMakeLists.txt`，以及按需要设置的 `src/`、`lib/`、`test/`、`skills/`。不在每个 module 下新增 service、adapter 等目录层次。

| 旧组件 | 迁移处理 |
| --- | --- |
| `cap_lua` | VM/任务迁入 `claw_lua_runtime`；工具 schema 迁入 `claw-cabi`；CLI 直接调用 runtime |
| `cap_agent` | RPC 层删除；会话/stream 逻辑迁入 `claw_agent_service`；绑定进入 `lua_module_agent`；`/session` 命令由 IM 接入层处理 |
| `cap_files` | 合并进 `lua_module_storage`，保留所需范围读取、复制、移动、目录和大小限制语义 |
| `cap_system` | 查询/重启合并进 `lua_module_system`；时间同步迁入 `claw_time_sync` |
| `cap_http_request` | 迁入 `lua_module_http/src/`，保留 allowlist、重定向校验、下载和大小限制 |
| `cap_web_search` | 迁入 `lua_module_web_search/src/`，返回搜索结果 table |
| `cap_llm_inspect` | 迁入 `lua_module_llm_inspect/src/`，保留现有独立推理客户端及媒体限制 |
| `cap_scheduler` | 任务对象和 tick 服务迁入 `claw_scheduler`；Lua 绑定独立 |
| `cap_router_mgr` | 绑定迁入 `lua_module_router`，直接调用现有 router API |
| `cap_im_platform`、`cap_im_local` | 网络后端迁入 `claw_im_platform`，Local/Web 独立为 `claw_im_local`；对 Lua 只暴露统一 `im` |
| `cap_mcp_client` | 迁入 `lua_module_mcp`，保留 MCP SDK 与 `mcp_mdns` |
| `cap_mcp_server` | 常驻服务迁入 `claw_mcp_server`；Lua 通过脚本描述导出 MCP 工具 |
| `cap_cli` | 迁入 `lua_module_cli`，保留命令 allowlist 和输出限制 |
| `cap_app_mgr` | 管理接口迁入 `lua_module_app`，App registry 保持独立；app_creator skill 随模块迁移 |
| `cap_skill_manage` | 固件管理入口迁入 Lua skill 模块；框架内部 skill 工具仍由 Rust 持有 |
| `cap_boards` | 生成器迁入 `lua_module_builder/tools/`，skill 归属 `lua_module_board_manager/skills/` |
| `lua_module_call_capability` | 删除；所有 `capability.call(...)` 改为具体模块 API |
| `app_capabilities.c/.h` | 删除；配置和生命周期按服务/模块职责分开 |

`app_claw/scripts/` 由 app 自己的 CMake 复制到 SYSTEM 的 `scripts/builtin/`，不扩展 Lua module 的资源目录规范。模块库仍由现有 builder 同步到 `scripts/builtin/lib/`。

## 3 依赖方向和状态所有权

### 3.1 Lua 和 Agent 的构建依赖

```text
claw-cabi / agent-framework → claw_lua_runtime → claw_utils、Lua、FreeRTOS
claw_agent_service         → agent-framework、claw_utils
lua_module_agent           → claw_agent_service、claw_lua_runtime
app_claw                   → 上述组件和其他 modules/services
```

runtime 通过注入的模块打开函数加载 module，因此不依赖 `lua_module_agent`。Rust 的通用 `claw-core`、`claw-agent` 和 `claw-tool` 不链接 ESP-IDF Lua 组件；固件专用绑定放在 `claw-cabi`。router 可以依赖 runtime 的提交 API，runtime 的 job 事件通过应用注入的回调输出，不能反向依赖 router。

### 3.2 消除 IM 和 Agent 的反向调用

当前 `claw_im_session` 经 `claw_cap_call("agent", ...)` 创建和打开会话，而 `cap_agent` 又调用 IM session 更新 pending request。迁移后使用单向依赖：

```text
claw_im_session → claw_agent_service → Rust AgentSystem
claw_agent_service → 应用注入的事件回调
app_event_bridge → claw_im_session + claw_event_router
```

Agent service 不依赖 IM session、Lua module 或 event router。应用事件桥在发布 `INPUT_REQUESTED` 前更新 IM pending request，在关闭/删除会话时同步清除绑定；不能等一个可能积压的 router 队列再完成这些状态更新。service 调用回调前释放自身锁，避免回调路径重入死锁。

| 状态/资源 | 唯一拥有者 | 生命周期 |
| --- | --- | --- |
| VM、任务记录、日志、取消标记 | Lua runtime 实例 | job 创建至清理 |
| 模块注册条目、模块私有配置对象 | runtime/应用持有的模块实例 | 注册至所有 VM 退出后 |
| Agent 会话、上下文、推理状态 | Rust AgentSystem | 应用生命周期及会话持久化 |
| session stream 消费权、输出聚合、输入回复路由 FIFO | Agent service 实例 | session open 至 CLOSED |
| chat 到 session 的选择、pending request、NVS 绑定 | IM session 实例 | 应用生命周期 |
| 平台连接和接收任务 | 各 IM 平台实例 | start 至 stop |
| 定时任务和持久化 | scheduler 实例 | create 至 delete |
| 路由规则和匹配队列 | router 实例 | create 至 delete |

新增/迁出的有状态 C 模块采用 opaque handle、`create/delete/start/stop` API。大对象通过堆分配，调用方栈上只保留句柄、小型参数和指针。无状态函数不强行添加空对象。

## 4 Lua Runtime 和模型工具接口

### 4.1 原生执行接口

下面列出接口族和所有权契约；结构体字段在实现时按这些实际用途定义，不添加未来扩展占位。

```c
typedef struct claw_lua_runtime_t *claw_lua_runtime_handle_t;

esp_err_t claw_lua_runtime_create(const claw_lua_runtime_config_t *config,
                                 claw_lua_runtime_handle_t *ret_handle);
esp_err_t claw_lua_runtime_start(claw_lua_runtime_handle_t handle);
esp_err_t claw_lua_runtime_stop(claw_lua_runtime_handle_t handle);
esp_err_t claw_lua_runtime_delete(claw_lua_runtime_handle_t handle);

esp_err_t claw_lua_runtime_submit(claw_lua_runtime_handle_t handle,
                                 const claw_lua_request_t *request,
                                 const claw_execution_context_t *context,
                                 claw_lua_job_id_t *ret_job_id);
esp_err_t claw_lua_runtime_get(claw_lua_runtime_handle_t handle,
                              claw_lua_job_id_t job_id,
                              const claw_execution_context_t *context,
                              claw_lua_job_snapshot_t *out_snapshot);
esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t handle,
                                 claw_lua_job_id_t job_id,
                                 const claw_execution_context_t *context);
```

同一头文件补充 list、tail、cancel_all、终态结果读取/释放和 job event callback；管理操作同样接收宿主上下文并检查 job 所有权，保留当前 UI 已使用的任务名、exclusive、replace 和增量日志语义。模块注册及退出清理接口放在 `claw_lua_module.h`，接收 runtime handle、打开函数及模块上下文。模块绑定采用例如 `lua_module_agent_register(runtime, agent_service)`、`lua_module_im_register(runtime, gateway, im_session)` 的显式依赖参数，不从全局查找服务。

契约如下：

- request 使用 `code` 或绝对 `path`，二者恰好一个；包含 `args_json`、timeout、模型内联结果预算，以及按需使用的任务名/exclusive/replace。模型结果预算不限制模块返回给 Lua 的中间数据。
- `submit` 返回前复制 code/path/args 和执行上下文中的借用数据。Rust 或调用方随后释放原始缓冲区是安全的。
- job ID 标识 runtime 持有的记录；查询结果由调用方持有自己的副本。C 分配的结果通过配套 C API 释放，Rust 不跨 allocator 释放。
- 注册在 runtime start 前完成；模块共享对象必须活到所有 VM 和清理回调结束。使用 `package.preload` 按 `require` 加载，不为每个 VM 预先打开全部设备模块。注册容量由编译模块清单确定或使用有界配置，不沿用固定 32 项而在新增模块后溢出。
- 每次执行使用独立 VM；C 服务状态通过注入的 handle 访问，不把 `lua_State *` 留给跨任务回调。
- 入口脚本的返回值按第 5.1 节归一化；不能只读取第一个返回值而丢弃 `nil, err` 中的错误。循环 table、不支持的 userdata、过深数据返回明确错误；超过内联预算的有效结果按第 4.5 节保存为文件引用。二进制大对象返回文件路径/句柄，不直接塞进模型上下文。
- stdout 为独立的有界日志。结果包含 `status`、`value` 或 `result_ref`、`error`、`log_next_seq`、`log_truncated` 等实际需要的字段；job 状态和业务结果不能由日志文本推断。
- `cancel` 表示收到停止请求，终态 `stopped` 才表示执行已停止。阻塞原生操作也必须检查 deadline/取消，不能只依赖 Lua 指令 hook。

### 4.2 固件业务仅保留一个 Lua 工具组

固定 4 个模型工具直接注册到 Rust ToolRegistry，不扫描任何 C descriptor：

| 工具 | 参数要点 | 返回语义 |
| --- | --- | --- |
| `lua_exec` | `code` 或 `path` 恰好一个；`args`、`timeout_ms`、`max_inline_result_bytes` | 前台执行代码/文件，异步等待完成后返回结构化结果或完整结果文件引用 |
| `lua_run` | `path`、`args`、timeout、name/exclusive/replace | 后台执行文件，立即返回 accepted 和 job ID |
| `lua_jobs` | `action=list/get/tail`；对应 selector、since_seq、max_bytes | 查询任务和日志；使用明确的参数校验 |
| `lua_stop` | `job_id` 或 `name` 或 `all`；可选 exclusive、wait_ms | 返回停止请求和当前状态，检查调用方所有权 |

4 个工具常驻可见，schema 大小固定。module 的 API 文档通过 `builtin_lua_modules` 索引按需读取。`runtime.modules()` 返回实际可用模块及文档位置；内联 `lua_exec` 配合 `storage.read_file/write_file` 完成首次读文档、创建脚本的闭环。

`lua_exec` 使用现有 `AsyncToolHandler`，`lua_run` 使用现有 `DetachedToolHandler`。二者向 runtime 提交任务，Rust future 通过完成通知等待，不阻塞 cooperative executor；不增加按模型参数改变 Tool handler 类型的机制。移除当前单线程 `CapabilityExecutor` 的通用调用队列。`lua_jobs/lua_stop` 使用短临界区的管理 API，不排在长脚本之后，也不消耗一个新 VM 槽。

前台工具 future 被取消时请求取消其对应 job，回调句柄用 job ID/拥有型状态管理，不能引用已析构的 future。后台 job 独立运行至完成、显式 stop 或所属 session 的硬取消；普通 turn 结束不取消后台任务。后台终态只产生一次完成通知，沿现有 Agent detached completion 路径交付，避免同时重复生成一条用户回复。

### 4.3 执行上下文和权限

`claw_execution_context_t` 放在 `claw_utils`，只承载实际跨边界需要的信息：来源、调用者身份、session/agent/turn/tool-call 标识、request ID、回复目标、correlation、deadline 和取消关联。使用宿主生成的对象，Lua 只能通过 `runtime.context()` 读取副本。

当前 Rust `ToolInvocation` 只有模型提供的 id/name/arguments，不能从 arguments 中推导身份。实施时给 `ToolRunner` 到 handler 的调用路径增加独立的宿主执行上下文，模型参数结构保持不变。通用 Rust 部分只携带所有权/调用标识和取消状态；高层 ID 在边界转换为 `claw-tool` 可独立定义的表示，不能让 `claw-tool` 反向依赖 `claw-core`。在 `claw-cabi` 边界映射为固件上下文。

回复路由由 Agent service 持有；应用给 Lua 工具适配器注入异步、只读的路由解析回调，按真实 session/turn 取得快照。解析不能阻塞 Rust executor：锁忙返回未完成状态，由 future 异步重试；接入与回调等待共享 2 秒期限，解决工具先于 stream consumer 看到 TURN_STARTED 的竞态。`claw-cabi` 调用回调而不链接 Agent service，避免构建依赖环；Agent service 生命周期必须覆盖该回调；服务最多保存 128 条路由历史和 32 个等待解析，关闭/删除会话清除历史，未知或被淘汰的路由明确失败。无 IM 来源的有效任务返回无回复目标，不能猜测最近一次 chat。

所有模块采用同一上下文；嵌套脚本和 thread 子 VM 继承调用者与限额，不能改成 SYSTEM 身份。model 发起的 session 操作只能作用于明确授权的会话；本次工具不得对正在等待它结束的同一 session 提交、响应或取消输入。跨会话提交采用异步方式。router/console 的权限由应用授予，不接受事件 payload 或路径自行声明身份。

复用现有权限机制；模块边界负责 HTTP allowlist、文件路径、会话所有权等具体检查。模块是否加载、是否可发现与权限是不同事实。运行环境不能通过原始 `io/os/debug` 或动态 C loader 绕过这些限制：逐项迁移现有脚本依赖，开放所需的标准库子集及受控 require。此处不承诺进程级隔离。

### 4.4 资源和执行顺序

从现有 64 KiB 脚本、4 个并发 job 和有界日志配置出发，改为有名字的配置项；对每个 VM 使用计量 allocator。C 模块分配的网络/媒体缓冲区单独计入操作预算，不能把 Lua heap 限额当成全部内存限制。

同步 `thread.run` 在当前任务内执行有界深度的子 VM，不提交到已被父任务占满的公共 worker 后等待。子 VM 继承剩余 deadline、取消状态和累计资源预算；异步 `thread.start` 才申请独立任务名额。子 VM 之间重新构造结果值或传递结果文件引用，不跨 VM 传递 Lua 对象地址。嵌套上限须同时考虑 C 栈和堆占用。

为路由短脚本保留一个有界执行通道，防止后台脚本占满 worker 后无法转发新输入或停止请求。路由任务仍必须遵守短 deadline；长操作通过后台 job 或服务异步请求执行。该通道由宿主选择，模型和规则参数不能借此获得更高权限。

router 按匹配顺序入队，复制事件和 args 后即可继续接收事件；同一事件的脚本动作顺序执行，不把 FIFO 入队误认为 FIFO 完成。显式启动的后台任务不保证完成顺序。跨动作依赖结果的流程合并为一个脚本，不再用 `last.output` 串接异步任务。入队失败返回明确 busy/error，不把“未接受”统计为成功执行。任务接受、完成、失败分别可观测。

取消采用协作方式：原生网络、队列、设备等待使用有限等待并检查取消；单次操作的有效 deadline 取自身限额与父任务剩余时间的较小值。接到 stop 后保持 `stopping`，直至操作退出并完成清理才进入 `stopped`。不能通过强删持锁任务来实现超时，也不能把 Lua 指令 hook 描述为能强制中断任意 C 调用。

### 4.5 模块数据 日志和模型结果分别限额

模块返回值不经过 `print`、job summary 或模型工具输出缓冲区。以 web search 为例，链路是 `原生搜索客户端 → Lua table/string → 脚本筛选或组合 → return → 模型结果序列化`。Lua 字符串使用 VM 内存中的动态分配；它受可用内存和 VM 预算限制，不受日志环形缓冲区或模型内联结果大小限制。

| 边界 | 限额及超过限额的行为 |
| --- | --- |
| provider/HTTP 响应进入设备 | `max_response_bytes` 控制网络数据量；超限明确失败。需要更大正文时使用显式下载到文件/分块处理接口 |
| C 模块向 Lua 返回值 | 直接构造 table 或按实际长度 push string；受模块操作预算和 VM heap 预算限制，不使用通用 `char output[固定大小]` 中转 |
| `print` 日志 | 独立 `log_bytes` 环形缓冲；允许淘汰日志，返回序号和 `log_truncated`，不影响业务数据 |
| Lua `return` 进入模型上下文 | `max_inline_result_bytes` 控制实际序列化后的字节数；超过阈值保存完整结果，返回有界的文件引用 |

`thread.run/start/list/get` 同样迁出当前 `THREAD_JOB_OUTPUT_SIZE = 4096` 的文本桥；子脚本结果不能先被截断再交给父脚本。`thread.sync` 消息队列仍保留明确的单消息/总空间上限，超限报错；大对象通过受同一访问策略约束的文件引用传递，不把队列扩大成无限缓冲区。

`max_inline_result_bytes` 可按调用调整，但受宿主配置上限约束；它不是模型 token 限额，统计 token 时还要计算 JSON 转义和工具消息包装。后台 `lua_run` 的最终结果使用相同规则。Lua Tools 不再保留旧 Rust 桥的固定 16 KiB 拷贝缓冲区。

结果编码器使用有上限的动态缓冲区，超过内联阈值时转为分块写文件，避免同时保留 Lua 对象、完整序列化字符串和 Rust 拷贝三份大对象。小结果通过拥有型 buffer+length 交给 Rust，大结果只交付 `result_ref = {path, format, bytes, expires_after_seconds, lifetime="runtime"}`。JSON 结构和 UTF-8 文本不能通过任意切断字符串来缩小。

结果文件根目录由应用通过 DATA 路径注入，例如 DATA 下的 `runtime/results/`；runtime 只清理自己拥有的文件。为这些文件设置单结果/总空间配额及明确保留期。文件在 VM 退出后仍可读取；调用方可以通过 storage 范围读取、再次用 Lua 筛选，或复制到用户目录长期保留。job 历史淘汰不得在声明的保留期内提前删除结果。

结果引用是临时资源，保留期止于 TTL 或本次 runtime 生命周期结束；重启清理上次 runtime 命名的结果/临时文件，不恢复旧任务。TTL 使用单调时钟，避免设备尚未同步 UTC 时给出错误的绝对过期时间。长期保留由调用方复制到用户目录完成。日志增量序号使用十进制字符串，避免长时间运行后超出 32 位 Lua 的精确数值范围。

文件写入失败、磁盘空间不足或达到单结果上限时，明确返回“脚本已执行，但结果交付失败”，不把部分结果伪装成完整结果，也不自动重跑有副作用的脚本。完整文件提交后才返回引用。日志截断与结果交付失败分别报告。

搜索模块先按网络/内存预算取得完整的结构化结果，脚本可只返回标题和 URL，也可原样 `return results`；后者是否内联由最终结果预算决定。大数据源使用文件/流式路径不会自动消除解析内存成本，实施时仍须计算 HTTP body、解析树和 Lua 值转换时的峰值并及时释放中间对象。

## 5 Lua 业务 API 契约

新迁移模块采用 `value, err`：成功返回值或 `true`；运行失败返回 `nil, {code, message}`。参数类型错误直接抛出 Lua error。已有硬件/storage/system API 的异常约定先保持；README 明确约定，不把本轮扩展为无关的全部硬件 API 改写。

新模块返回 Lua table，JSON 只在模型、HTTP/MCP 协议、配置文件等边界编码。凭据保留在应用注入的私有配置对象中，不写入 Lua 全局或文档返回。

### 5.1 跨边界的数据和错误

入口脚本允许以下返回形态：无返回值或单个 `nil` 为成功的 null；单个值或 `(value, nil)` 为成功；`(nil, {code, message})` 为业务失败。旧模块的 `(nil, error_string)` 可在入口归一化为带错误码的失败。其余多返回值明确报 `invalid_return`，调用方需要打包为 table；不能忽略第二个及后续返回值。`false` 本身是合法成功值，不等同于执行失败。Lua 抛错、取消/超时、模块业务失败与结果编码/持久化失败分别报告；后者不表示此前副作用没有发生。

模型参数、JSON module、子 VM 参数及 runtime 结果编码使用一致的数据规则：

- JSON null 用 `json.null` 哨兵保留，不能解码为会删除字段/造成数组空洞的 Lua nil。空数组与空对象通过 `json.array({})`、`json.object({})` 明确区分；解码时保留该类型信息。普通非空连续整数键 table 可推断为数组，普通空 table 默认对象；稀疏/混合键 table 要求显式整理，不悄悄改键或丢元素。
- 业务 ID 使用字符串。经过 double 数字表示的边界只保证安全整数范围，超范围整数必须使用字符串或明确报错，不静默舍入；拒绝 JSON 不支持的 NaN/Infinity。
- Lua 字符串可以是字节序列。C/Lua 数据交接使用 pointer+length；进入 JSON 时按 UTF-8 文本校验，内嵌 NUL 必须正确转义，无法保留它的现有编码路径须明确拒绝。非文本二进制使用文件/显式编码，不走 C 的零结尾字符串接口。
- null/数组标记及类型检查只属于值转换层，不形成另一套按业务名称分发的 registry。现有 `json` module 和 thread 参数转换须一同修正，不能只修新 runtime 的最终输出。

### 5.2 模块入口

| 模块 | 首批接口 | 关键契约 |
| --- | --- | --- |
| `runtime` | `context()`、`modules()` | 返回副本；模块索引与实际加载策略一致 |
| `thread` | `run(path,args,opts)`、`start(path,args,opts)`、`list/get/stop`；保留 sync API | run 返回结构化 `value, err`；start 返回 `{job_id,status}, err`；取消旧 `true, output_string` 桥并迁移调用脚本；同步对象按授权作用域隔离，显式共享由宿主授予 |
| `agent.session` | `create({persistence})`、`open(id)`、`list()`、`submit(id,text)`、`respond(id,request_id,text)`、`input({...})`、`interrupt/cancel/close/delete(id)` | create/open 分开；submit/input 返回 accepted，不等待推理结果 |
| `im` | `send_message({...})`、`send_image({...})`、`send_file({...})`；`session.get/select/command(...)` | 缺省回复目标从执行上下文读取；显式目标仍检查授权；保留平台支持差异 |
| `storage` | 现有 API；补充 `copy_file`、范围读取和写入模式 | DATA 根通过 `get_root_dir()`；SYSTEM 只读；结果大小有界 |
| `system` | 现有 time/info/heap API；增加 `restart()` | 完整覆盖现有设备信息；重启前完成必要的响应/刷写流程 |
| `http` | `request({url,method,headers,body,timeout_ms,max_bytes,output_path})` | 返回 status/headers/body 或保存路径；HTTP 非 2xx 是响应数据，传输失败是 err |
| `web_search` | `search({query,max_response_bytes})` | 返回结果数组；响应预算独立于日志/模型结果预算，保留配置的 provider 和已有返回数量语义 |
| `llm_inspect` | `inspect_image({path,prompt,...})` | 图片大小、能力及 provider 配置检查沿用现有实现 |
| `scheduler` | `list/get/add/update/remove/enable/pause/resume/trigger/reload` | add/update 接收 table；enable(id,bool)；返回 typed table，服务负责落盘 |
| `router` | `list/get/add/update/delete/reload` | 接收新规则结构；校验通过才原子替换持久文件 |
| `mcp` | `discover({...})`、`list_tools({...})`、`call_tool({...})` | 返回远端结果的结构化表示；远端 isError 不被当作成功业务结果 |
| `mcp_server` | `register_script({...})`、`start()`、`stop()` | 保存脚本路径、输入描述和拥有型数据；不保存短命 VM 的 Lua closure |
| `cli` | `run(command_line)` | 只能执行注册的命令；有界输出和串行捕获；禁止递归执行自身 |
| `event_publisher` | 保留现有发布 API，`source_cap` 改为 `source` | source 是事件来源标识，不赋予调用权限 |

MCP server 的输入描述首先覆盖当前 SDK 已支持的 string properties，避免在本轮承诺完整 JSON Schema 编译器。MCP 请求通过 runtime 执行注册脚本，超时/断连请求取消对应任务。服务持有导出项，VM 退出不会留下悬空 callback。MCP 协议所需的工具描述独立存在，不反向注册到 Agent ToolRegistry。

## 6 Agent 接入和 Event Router

### 6.1 Agent 服务接口和事件所有权

`claw_agent_service_create/delete` 管理接入对象，持有应用拥有的 AgentSystem 引用。其 session API 直接映射现有 `claw_agent.h`，增加接收宿主执行上下文的 submit/respond/input 操作；不使用 JSON RPC envelope。

必须保留：

1. `input` 有 request ID 时回应原请求；无 request ID 时先 interrupt，再 submit。
2. 每个 session 只有一个 stream consumer，接收的事件使用 `claw_agent_event_free` 释放。
3. 每次成功提交的回复目标进入 FIFO，与后续 user turn 对齐，不能用最后一次路由覆盖所有排队输入。
4. OUTPUT_DELTA 在原生接收任务中聚合，OUTPUT_END 后才发布完整消息；router 队列不接收逐 token 事件。
5. `close`、`delete`、`cancel`、`interrupt` 保持已有不同语义；session 生命周期不绑定到执行一次脚本的 VM。
6. 服务拒绝接管由其他 C consumer 打开的 stream；诊断 CLI 通过同一原生服务拥有独立 ephemeral session，由有界邮箱观察事件，不直接消费 Rust 流。

原 `cap_agent_session_command.c` 移到 IM session 的命令处理实现，通过 `im.session.command` 暴露。普通 IM 消息的 `<message ...>` 包装和 pending approval 选择逻辑各保留一份。

### 6.2 Router 动作收敛

保留 `run_script`、`emit_event`、`drop`。删除 `call_cap`、`send_message`、cap 字段、caller 字段，以及 C 中硬编码的“默认调用 agent/发送 agent 输出”分支。发送消息、处理 `/session` 和提交 agent 输入改为系统 Lua 脚本。

`source_cap` 全面改为 `source`；`claw_cap_event_route_t` 改成 router 自有的路由结果类型；`cap_output_size` 改为实际使用的脚本结果限制或删除。现有事件匹配、规则优先顺序、consume_on_match 和持久化语义保留。

规则示例：

```json
{
  "id": "im_any_message_agent",
  "enabled": true,
  "consume_on_match": true,
  "match": {"event_type": "message", "event_key": "text", "content_type": "text"},
  "actions": [{
    "type": "run_script",
    "input": {
      "path": "/system/router_scripts/agent_input.lua",
      "args": {"text": "{{event.text}}"}
    }
  }]
}
```

`agent_input.lua` 的等价展开：

```lua
local agent = require("agent")
local ctx = require("runtime").context()
local receipt, err = agent.session.input({
    session_id = ctx.session_id,
    request_id = ctx.request_id,
    text = args.text,
})
if not receipt then error(err.message) end
return receipt
```

模块使用 runtime 内部的真实上下文检查权限和回复目标；上面的 Lua table 只传业务参数。另一条 out_message 规则执行 `im_send.lua`，由 `im.send_message` 发送。启动脚本和 `/session` 脚本采用相同路径。

router worker 在有序执行中等待每个 Lua job 的终态，因此 `fail_open` 覆盖校验、提交和脚本执行失败；发布回执仍只代表入队。复杂回退和跨操作结果依赖写进同一脚本，已被下游接受的副作用不会被失败或取消回滚。旧规则迁移必须识别结果链删除这一语义变化。

## 7 应用启动 关闭和配置

应用实例及其装配对象分别持有 runtime、agent service、router、scheduler、gateway、IM session、各平台及可选 MCP server 等明确 handle。`app_claw.c` 统一管理启动与清理顺序，`app_lifecycle.c` 管理外部请求计数及唯一的清理任务；不提供 name→JSON-call 的通用查找/分发接口。

启动顺序固定为：

1. 挂载 SYSTEM/DATA，设置 `claw_paths`，校验配置及规则格式；仅对缺失文件复制 recovery 默认值。
2. 创建 Lua runtime 和各服务对象，保持事件生产者停止。
3. 给 runtime 注册模块并注入已创建的服务 handle；配置 SYSTEM/DATA 脚本加载路径。
4. 通过 `claw_agent_config_t` 注入 runtime handle，构建 Rust Lua Tools，初始化 AgentSystem；随后绑定 Agent service。
5. 注册应用事件桥、IM 输入处理和模块清理回调，加载并校验 router/scheduler 数据。
6. 启动 runtime、AgentSystem、router 和事件桥；最后启动 IM 接收、scheduler、time sync、MCP 请求接收和 CLI。
7. 发布一次 startup 事件。

删除按资源使用关系进行：先停止外部输入和定时生产者，停止 router 新提交，取消/排空 Agent 和 Lua 工作，停止 stream/任务并等待清理，最后删除依赖对象。runtime 必须活到 Agent Lua Tools 释放；模块引用的服务必须活到所有 VM 清理完成。启动任一步失败都按已创建对象清单回收。

| 配置/接口 | 处理 |
| --- | --- |
| `enabled_cap_groups`、NVS `en_cap_groups` | 删除；平台启用迁入 `enabled_channels`，scheduler/time_sync/MCP server 用各自明确开关 |
| `llm_visible_cap_groups`、NVS `vis_cap_groups` | 删除；不创建另一套业务工具可见性清单 |
| `enabled_lua_modules` | 保留，只控制 Lua API 可用性，不自动启停 IM 连接等服务 |
| `CONFIG_APP_CLAW_CAP_LUA` | 改成 runtime 编译选项；所有 modules manifest 的依赖同步更新 |
| 其余 `CONFIG_APP_CLAW_CAP_*` | 按真实职责改成 MODULE/SERVICE/CHANNEL 选项；无用开关删除 |
| `/api/capabilities`、CapabilitiesPage | 删除；现有 Lua modules 页面负责模块列表，渠道/服务配置归入各自设置 |
| `app_capabilities_register_external_group` | 删除；板级扩展使用现有外部 Lua 模块注册入口并显式装配服务 |
| `cap ...` 诊断命令 | 删除；改用 Lua exec/run/jobs/stop 和已有服务诊断命令 |

平台后端 readiness 由自身 start/stop 状态维护；gateway 不再查询 `cap_group_id`。发送时检查后端状态并返回错误。配置热更新使用服务自己的锁和替换对象机制；需要重新注册模块的设置明确要求重启，不假装热卸载已被 VM 使用的模块。

## 8 Skills 文件系统和已有数据

删除 C skill metadata、`claw-skill`、`c-legacy/skill` 和相关 ABI 中的 `cap_groups` 字段及 `claw_skill_load_active_cap_groups`。skill 激活负责知识和流程，不授予执行权限。本轮不新增另一个“激活后解锁模块”字段。

同步更新所有组件 skills、`skill_creator`、`skills_lab_downloader/search`、builtin 文档生成器、板级 overlays、示例和 Rust skill fixtures。`builtin_lua_modules` 的索引描述使用内联 Lua + storage 读取文档，删除独立 `read_file` 工具依赖。

路径规则保持：

- 内置路由脚本与模块库位于 SYSTEM；用户脚本、rules、scheduler 数据及生成文件位于 DATA。
- C 使用 `claw_paths_join(CLAW_PATH_DATA, ...)`；Lua 使用 `storage.get_root_dir()` 和 `storage.join_path()`。
- skill 里的内置脚本引用使用 `{CUR_SKILL_DIR}/scripts/...`。
- 修改源树和生成脚本，不手工修改 `build/system_fs_image/` 或已生成模块文档。

一次性迁移工具接受旧配置导出、router/scheduler 数据和 skill/script 目录，输出到独立目标目录：

1. 生成预检报告，列出旧配置键、动作、`source_cap`、skill metadata 和 capability 调用位置。
2. 对确定结构进行转换：配置组到模块/渠道开关、source 字段、标准 IM/Agent 规则和固定签名调用。多步依赖 `last.output` 的规则生成一个 Lua 流程。
3. 不以正则盲改任意 Lua 程序。动态 capability 名称、无法证明等价的流程和未知外部组标为人工迁移项，返回失败状态。
4. 验证新配置和脚本，再安装到 DATA；安装前保存原始文件，单文件采用临时文件和 rename，整批安装保留恢复清单。不得把未知旧数据当成损坏而覆盖为默认值。

新版固件只识别新协议。旧规则或旧 skill 依赖被报告为不兼容；保留诊断和配置入口，不静默启用另一条默认业务路径。Rust 持久化的旧工具可见性覆盖、已加载组名和未完成工具调用也要纳入升级处理：清除失效的展示状态，旧未完成副作用调用标为已中断，不能重放或映射为新 Lua 执行；会话历史和记忆保留。

## 9 分阶段实施和验收

| 阶段 | 具体改动 | 完成标准 |
| --- | --- | --- |
| P0 建立基线 | 固定当前典型任务；盘点编译组件、业务入口、rules、skills、配置、调用者和数据格式 | 旧入口迁移表完整，记录现有按需加载工具的 token/时延/内存数据 |
| P1 提取 Runtime | 从 cap_lua 拆出 runtime；增加 code 执行、结构化结果、实例所有权、上下文、限额、完成通知、路由执行通道；修正 JSON 和 thread 跨 VM 数据路径 | 脱离 claw_cap 的组件 test app 能完成执行/取消/并发/清理；第 5.1 节数据和错误契约通过；所有现有 Lua modules 切换注册 API |
| P2 迁移业务模块 | storage/system/http/search/inspect/MCP client/CLI；提取 scheduler/time_sync/MCP server 服务；迁移 board skill 生成 | 本阶段涉及的旧 cap 功能有明确模块入口；退出 VM 后资源和常驻服务符合所有权契约 |
| P3 Agent 与 IM | 提取 Agent service、IM 平台，完成 agent/im modules；移除 IM session 的 JSON RPC；建立应用事件桥 | 普通输入、/session、权限回复、队列回复路由、流式输出聚合、关闭和恢复均工作；无组件循环依赖 |
| P4 接入 Rust 工具 | 增加宿主工具上下文；直接注册 4 个 Lua Tools；删除 CapTool/CapabilityExecutor 和 claw_cap ABI；注入 runtime handle | 完整 agent 通过 Lua 调用业务模块；前台取消、后台完成、job 查询/停止与多个 session 不互相阻塞 |
| P5 切换 Router 与数据 | 业务动作迁入脚本；删除 call_cap/send_message 和内置业务 fallback；迁移 source/规则/skills/持久化展示状态 | IM → router → Lua → agent → event → Lua → IM 闭环通过；规则原子更新和旧数据预检有效 |
| P6 删除旧层与配置 | 物理删除所有 claw_capabilities、claw_cap、通用 bridge、app_capabilities；清理 manifests、Kconfig、Web UI、CLI、builder、board overlays | 新源码和链接产物不依赖旧符号；干净构建和开启可选组件的构建均通过 |
| P7 文档与发布验收 | 同步中英文现有文档、AGENTS/设计约束/spec；刷新 Rust snapshots 和固件预编译库；运行功能与升级矩阵 | 第 10 节验收通过，发布产物不包含临时适配代码 |

迁移分支可暂时保留旧入口以便逐步构建，旧入口只能委托新实现，不复制业务状态。它们在 P6 必须全部删除，不增加运行时的新旧模式选项。各阶段执行受影响的必要检查，最终统一完成全量矩阵。

P4 切换 Agent 工具前，必须先验证数据无静默丢失、原生操作取消、嵌套调用不自锁、VM 退出资源回收以及副作用失败不自动重放；不能以简单 Lua 示例运行成功替代这些前置条件。第 11 节列出边界风险和对应约束。

## 10 验证矩阵和删除完成条件

### 10.1 行为验证

| 场景 | 必须验证 |
| --- | --- |
| Lua 启动闭环 | 只用 Lua Tools 发现模块、读取文档、创建脚本并执行 |
| 大结果和日志分离 | 超过 4 KiB/16 KiB 且在操作/VM 预算内的搜索结果可由 Lua 完整处理；日志淘汰不损坏结果；超内联预算的结果在 VM 退出后可通过引用完整读取；存储失败不触发脚本重跑 |
| 数据和错误往返 | 含 null 的对象/数组、空数组/对象、长 ID、内嵌 NUL、非 UTF-8、稀疏 table；覆盖 JSON/模型参数/thread/最终结果；`return module.call(...)` 不吞掉错误或多返回值 |
| 任务和控制 | 前台/后台、4 个长任务满载、router 新输入、停止、replace/exclusive、日志 tail；控制操作仍可执行 |
| 资源异常 | 语法错误、OOM、无限循环、HTTP 卡住、媒体超限、部分初始化失败；在 Lua push/构造结果处分配失败时也释放 C buffer/锁；清理无悬空回调 |
| 部分成功和未知结果 | 写文件成功后发消息失败；服务端可能接受请求后客户端超时；副作用成功后结果编码/存储失败；错误保留阶段信息且不自动重跑整个脚本 |
| Agent 会话 | submit/input/respond 语义、两次排队输入的不同回复目标、close/delete、restart 后持久 session |
| 嵌套调用 | agent → Lua → 另一个 session 异步提交；同 session 重入被拒绝；所有父 job 同时 thread.run 不等待公共 worker；子任务继承限额/取消，结果超过 4 KiB 不被文本桥截断 |
| 并发和生命周期 | 不同 session 的同名同步对象/结果文件按权限隔离；配置切换时正在执行的操作使用有效快照；VM 退出后服务回调安全；脚本更新 router 规则不持锁等待自身 |
| IM | Web/local 与一个外部平台的收发；所有编译支持平台的注册/start/stop；不支持的媒体返回明确错误 |
| 路由和调度 | startup、手动触发、定时触发、emit_event/drop、规则顺序、失败处理、任务持久化和重启恢复；同事件动作的完成顺序、事件反馈循环和队列满载均有界 |
| 模块和系统路径 | 禁用/未编译模块、DATA/SYSTEM 同名 skill 优先级、SD 卡 DATA 根、板级 SYSTEM overlay |
| MCP | client discovery/list/call；server 脚本导出、请求超时、VM 退出后注册项有效 |
| 迁移 | 已知旧配置/规则可转换；动态 Lua 调用、未知组和部分失败不覆盖原数据；旧未完成任务不重放 |
| 上下文收益 | 对比整个任务的 schema、文档、代码、结果和重试 token；同时记录往返次数、完成率、耗时和峰值内存 |

新增测试放在 runtime/Agent service 的组件 test apps、Lua modules 的 `test/`、现有 Rust tool/session harness 和迁移工具 fixtures。测试应覆盖生命周期和故障语义，不为简单文件移动编写镜像测试。

### 10.2 构建和接口检查

Rust API 改动完成并审查后运行：

```bash
cd agent-framework
./update-public-api-snapshots.sh
./check.sh
./harness.sh
./build-idf-staticlib.sh
```

`agent-framework/CMakeLists.txt` 默认使用预编译 `libclaw_cabi.a.zst`。必须更新脚本支持的 esp32s3、esp32c5、esp32p4、esp32s31 全套产物，否则只执行 `idf.py build` 可能仍然链接旧 ABI。开发阶段可以显式关闭预编译路径使用源码构建；发布前恢复并验证新归档。

固件至少执行：

```bash
. "$IDF_PATH/export.sh"
cd application/edge_agent
idf.py bmgr -c ./boards -b esp32_S3_DevKitC_1
idf.py build
```

组件/依赖移动后从干净构建目录验证，并增加启用 MCP client/server、CLI 和各 IM 后端的编译配置；只检查默认关闭这些功能的板配置不足以证明删除完整。硬件运行覆盖 S3，另选支持 PSRAM/SD 的现有板验证存储与资源路径；其余固件构建按实际受影响板配置执行。

前端运行 `pnpm build` 和 `pnpm typecheck`。中英文 docs 修改后运行 `pnpm run check:doc-lines` 和 `pnpm run build`。更新现有 `reference-cap/*`、`reference-core/claw-cap.mdx`、router、Lua、配置、skills 和实现扩展指南，调整导航及旧站点链接，不为每个新 module 新建一篇页面。同步修订 `AGENTS.md`、`.agents/design.md`、`.agents/docs.md` 和 `.agents/spec/claw-skill-spec.md`；删除或改写已经失效的 `.agents/design/capability.md` 约束。

### 10.3 删除完成条件

- [x] `components/claw_capabilities/`、`components/claw_modules/claw_cap/` 和 `lua_module_call_capability/` 不存在。
- [x] 生产 C/Rust 源码、headers、CMake、manifest 和 Kconfig 不含旧 `claw_cap_*`、`cap_*` 业务符号及旧组件路径。
- [x] agent-framework 链接依赖改为 Lua runtime，新静态库无旧 claw_cap 导入符号。
- [x] 业务脚本/skills/默认规则/板级 overlays 不含 `capability.call`、`call_cap`、`cap_groups` 或 `source_cap`。
- [x] 正常 Web API/UI、CLI、配置 schema/NVS 写入路径不再暴露 capability 设置；只读迁移导出保留旧选择字段用于离线转换。
- [x] skill C/Rust ABI、生成器和 snapshots 已移除 capability metadata。
- [x] router 不依赖 agent/im modules，runtime 不依赖任何业务 module，Agent service 不反向依赖 IM session。
- [x] 旧字符串仅保留在迁移读取/拒绝旧数据的边界、迁移 fixtures、历史设计/迁移报告和明确的迁移说明中；不以全库字符串零命中代替语义审查。
- [x] 所有旧组件的实际功能均有新归属或明确保持的内部实现，尤其是可选 MCP server、CLI 和 board skill 生成。

## 11 边界风险和实施约束

以下区分当前实现中能看到的问题与新架构必须防止的退化，不表示所有场景都已发生。它们需要在迁移模块时逐项落实，而不是通过统一扩大缓冲区解决。

| 风险 | 具体表现 | 实施约束 |
| --- | --- | --- |
| 隐藏的数据通道 | thread 当前仍有 4 KiB 输出桥，sync queue 默认单消息 256 字节；只改 lua_exec 不会修复这些路径 | 跨 VM 使用相同结构化结果契约；队列超限显式失败，大数据传引用 |
| 类型和错误丢失 | 当前 JSON null 转 nil、空 table 不能区分数组/对象、数字经 double；只收一个返回值会吞掉 `nil, err` | 按第 5.1 节定义无歧义的数据与错误规则；所有边界一起验证 |
| 峰值内存超预算 | HTTP body、解析树、Lua table、子 VM 结果和序列化拷贝叠加；VM heap 限额管不到 C malloc | 单操作及调用树累计预算；及时释放中间对象；按需流式/文件处理，分别检查内部 RAM 与 PSRAM 的实际需求 |
| 超时后仍在执行 | Lua hook 只在 VM 执行指令时检查；阻塞原生函数仍可能持有连接或锁 | deadline/取消传至原生服务，等待有界，清理后才报告停止；已发出的远端请求可能仍成功 |
| 嵌套等待形成环 | 多个父任务等待同一满载 worker 池中的子任务；agent 等 Lua，Lua 又同步等同一 agent | 同步子 VM 不再占公共 worker；限制深度和累计预算；Agent 提交异步，同 session 重入拒绝 |
| Lua 错误跳过 C 清理 | C 分配缓冲区后 `lua_push*` 因 OOM 抛错，后续 free 不执行；持锁时抛错会遗留锁 | 参数校验尽早完成；不持服务锁调用可能抛错的 Lua API；资源在可能抛错前进入可回收所有权，使用受保护调用边界并验证分配失败路径 |
| VM 和服务寿命不一致 | VM 退出后网络/媒体回调仍引用 closure 或 lua_State；其他任务直接操作 VM | 常驻资源属于原生服务；job 资源统一清理；异步通知通过拥有型事件交给 VM 所属任务，不保存失效 Lua 引用 |
| 并发暴露共享状态问题 | 从串行 capability executor 迁至并发 VM 后，服务配置/句柄被同时修改；thread.sync 的全局名称跨 session 碰撞 | 服务明确锁与快照所有权；同步对象按授权作用域命名；结果引用遵循同一文件访问策略；router 获取规则快照后释放锁再执行脚本 |
| 组合调用部分成功 | 文件已写入，随后发消息失败；收到响应前超时，无法确认服务端是否执行 | 脚本不是事务；保留失败步骤和已有结果，服务支持时使用幂等键；禁止默认重试整个有副作用脚本，不承诺通用 exactly-once |
| 异步改变事件语义 | 按顺序入队却乱序完成；脚本发出的事件再次命中原规则形成循环 | 同事件串行调度，明确 accepted/done；宿主维持 correlation 和有界派生深度，队列/执行配额有界；异步失败不伪装为原路由同步失败 |
| 动态脚本与观测脱节 | 提交 path 后文件被更新；只有“lua_exec 成功”难以知道执行了哪些业务操作 | path 在任务开始时有界读取并固定该次入口内容，记录路径/内容摘要；需要固定内容时提交 code；模块操作继承调用标识并记录阶段、耗时与结果，避免记录凭据和完整敏感正文 |
| 上下文收益被额外开销抵消 | 工具 schema 变少，但每次都读文档、生成长 Lua、修语法和处理大量结果；短事件还增加 VM 初始化成本 | 测量整个任务的 token/往返/完成率及延迟，复用系统脚本与按需文档；必要的原生服务间调用继续使用 C/Rust API，不强制绕经 VM |

持久 scheduler/MCP script 注册默认在每次触发时读取当前脚本版本；job 的 accepted 不承诺已经固定 path 内容。DATA 脚本更新采用完整文件替换；执行时记录实际加载版本。运行中首次 require 的 DATA 库也可能更新，不把入口内容摘要误称为整个依赖树的快照。

## 12 实施记录

用户已同意本方案及实现前的默认建议，授权分批实现并提交。起点为 `6049f04f`，实现分支为 `codex/lua-modules-refactor`。业务工具收敛为四个 Lua Tools，保留 Rust 框架控制工具；旧数据采用一次性离线迁移。

- P0：核对现有组件，补入 App 管理和固件 skill 管理的归属；建立固件及 Rust 检查基线。
- 第一批（P1 的值转换部分）：新增独立 runtime 组件中的 JSON codec，统一 json module、脚本 args 和 thread args；保留 null/空容器/内嵌 NUL，拒绝有损整数及稀疏混合 table。编码可分块写出，解码直接使用 Lua allocator，避免额外原生解析树。当前固件使用 32 位 Lua，整数优先用 lua_Integer，小数遵循目标 Lua 浮点精度。
- 第一批验证：S3 board manager 生成和 `idf.py build`；32/64 位 Lua 的 ASan/UBSan、分配失败清理与 Python JSON 对照测试；中英文文档对齐及 docs build。Rust 起点 `check.sh` 通过。完整任务 runtime 与旧能力删除尚待后续批次。
- 第二批：独立 runtime 的对象生命周期、模块注册、任务管理、宿主身份、计量 VM allocator、嵌套执行、日志环和分块结果存储；C API 不依赖 capability。主机测试验证取消/超时/清理、四任务满载时的 Router 通道、会话隔离、超过 4 KiB 的子 VM 结果、结果 TTL/历史淘汰/配额失败和错误传播。S3 固件构建通过；旧入口切换及业务模块迁移继续在后续批次进行。
- 后续批次按第 9 节执行；每批记录实际变更与验证结果，发布条件仍以第 10 节为准。

- 第二批（P1 的执行内核）：实例化任务、VM 限额、宿主上下文、取消和结果文件存储；ASan/UBSan 验证生命周期、会话隔离、嵌套执行、大结果与日志隔离、配额和 TTL；S3 固件编译通过。
- 第三批（P1 的应用接入）：全部现有 Lua module 注册传入 runtime，应用与 Launcher 直接管理 runtime，旧 cap_lua 仅作迁移期间入口适配，旧 VM/async runner 实现已删除。thread 改为值/结构化错误；异步子任务继承预算、截止时间和单向取消；同步对象由 runtime 持有，按 principal/session 隔离，VM 退出释放所持锁。
- 第三批验证：真实 Lua + 生产 thread 绑定的 15 个集成场景、ASan/UBSan、子任务限额与协程退出锁清理均通过；S3 edge_agent 与独立 thread_smoke_test 构建通过。audio_smoke_test 的旧 fixture 仍引用已失效的 audio_private.h/虚拟 codec 协议，其构建问题留待 P7 按当前 audio_hub 接口修复；本批未声明设备执行或音频功能测试通过。Web simulator 的注册声明已迁移，当前主机未提供 Emscripten，尚未构建。

- 第四批（P2 的 HTTP、搜索和文件）：新增 runtime/http/web_search modules；删除 cap_files、cap_http_request 和 cap_web_search。storage 提供有界分段读取、二进制复制及追加/独占写入。HTTP 响应和头部显式限额、逐跳检查重定向、下载先写临时文件；web_search 保留原始字段并返回 table。原生响应缓冲共享 VM 预算，Lua OOM 的文件/连接清理由 userdata 和 __close 保证。runtime.modules() 按实际注册和搜索路径发现模块、库及文档；context() 提供宿主身份的副本。
- 第四批验证：真实 Lua 的 ASan/UBSan、全部 thread 集成测试、三种搜索 provider 解析、HTTP 二进制/超限/重定向/下载、连续 OOM、存储分段/复制与结果会话隔离测试通过；SDK 网络由主机测试替身驱动，不代表实际联网或设备运行。S3 构建通过后提交；后续仍需迁移其他业务和 Rust 工具表。

- 第五批（P2 的包管理和图片理解）：新增 app/skill/llm_inspect modules，删除对应 capability 适配层；原生 App/Skill registry 保持独立，框架 skill_reload 保留。图片理解配置和执行资源归模块实例，单请求准入、配置替换保留在途请求快照，HTTP 的超限/取消/操作期限错误不可被 SDK 吞掉。App/Skill 下载脚本改为直接调用 http/storage 并返回结构化结果；移除对 debug 库和旧输出文本格式的依赖。
- 第五批验证：生产图片 provider/HTTP/Lua 绑定的 ASan/UBSan 集成测试覆盖配置在途更新、busy、超限、NUL、取消、超时；原 provider 转换测试和实际下载脚本的离线集成测试通过。网络和图片编码由主机测试替身提供，不声明设备联网推理验证。固件 S3 构建通过后提交。

- 第六批（P2 的系统与时间）：删除 cap_system；system module 提供结构化系统查询、延迟重启和异步时间同步请求。秒/毫秒时间戳使用整数，超出 32 位 Lua 整数范围时返回十进制字符串，避免浮点丢失精度。独立 claw_time_sync 服务持有 SNTP worker，显式 create/start/stop/delete，SDK 单例互斥、网络就绪门控、请求合并和有界停止；服务不随 Lua VM 结束。
- 第六批验证：时间服务的主机 ASan/UBSan 生命周期/重试/停止测试、system module 的精度/查询/重启定时器清理测试、完整 runtime/thread 回归测试通过。S3 构建通过；尚未在硬件上验证 SNTP 或重启。

- 第七批（P2 的调度）：删除 cap_scheduler；claw_scheduler 实例持有 worker、规则和持久状态，scheduler Lua module 接收 table 并返回完整值或明确错误。CLI 同步接入原生句柄，移除固定 8 KiB 输出桥。事件发布不持状态锁，同条目在途修改返回 busy，停止等待有界；修复暂停无法恢复、短 interval 从历史起点逐步循环、一次性任务提前手动触发后重放等问题。定义落盘和运行计数检查点的成功语义分开，拒绝截断、未知字段、深层/超限 JSON。新的 NVS namespace 为 scheduler，旧 cap_sched 状态的离线转换在迁移批次处理。
- 第七批验证：真实 Lua + 生产调度器的 ASan/UBSan 测试覆盖并发查询/重入修改、停止超时、接受与失败状态、暂停/恢复、重启不重放、NVS 提交失败、文件写入失败和备份恢复、超过 8 KiB 的列表、毫秒精度及 Lua OOM 清理。S3 构建通过；未执行设备定时或掉电测试。

- 第八批（P2 的板级文档）：删除 cap_boards，生成器移至 skill_builder；board_manager 所属的 board_hardware_info 在各自 build/generated_skills 目录生成，仍独立于 Lua 绑定开关提供硬件清单。Skill 同步器支持显式生成目录并沿用冲突检查及过期文件清理，停止向公共源码目录写入不同板型的生成结果。
- 第八批验证：生成目录隔离、Skill id 冲突拒绝和过期文件清理测试通过；S3 构建及 SYSTEM 中实际封装的板级说明核对通过。

- 第九批（P2 的 MCP client）：删除 cap_mcp_client，mcp module 直接使用固定版本 MCP SDK 2.0.2。每次操作拥有 engine/manager/连接，HTTP 与 SSE 响应在接收时限长并参与 VM 原生缓冲预算，保留完整结构化结果及 isError 错误详情；初始化协议协商、会话头、远端 JSON-RPC 错误和 allowlist 明确处理。SDK 16 位长度接口限制响应为 65,535 字节，超限显式失败；不自动重试，不把大结果引用误称为绕过 SDK 限制。
- 第九批验证：真实 MCP SDK + Lua 32 位 ABI + runtime 的 ASan/UBSan 测试通过，覆盖 JSON/SSE/握手、40 KiB 结果、远端失败、响应/头部限长、坏 id/协议、取消/超时、并发 busy、连接释放；S3 单独启用 MCP client 的完整构建通过。mDNS 的旧全局配置将在服务端迁移时改为共享的宿主对象；网络取消仍以 SDK 事件或本次 socket timeout 为检查点。

- 第十批（P2 的 MCP server）：删除 cap_mcp_server，新增 claw_mcp_server 常驻对象和 mcp_server Lua module，导出项复制脚本定义，不保存 VM closure。宿主拥有共享 mDNS 实例，移除 mcp_local 全局配置；mcp_protocol 统一固定 SDK 版本和有界 JSON 检查。HTTP 请求串行执行，限定输入和会话数，使用独立 MCP 身份提交 job；断连、请求期限、会话删除/过期及服务停止会协作取消相关任务。SDK 无 user_ctx 的回调通过严格限定于同步请求的线程局部指针衔接，禁用会逃逸至 SDK worker 的 task augmentation。standalone MCP point 原有工具改成注册打包 Lua 脚本。
- 第十批验证：真实 SDK/Lua/runtime + HTTP socket/mDNS doubles 的 ASan/UBSan 通过，覆盖注册 VM 退出、更新脚本、SDK 参数缺省兼容、JSON-RPC 参数错误、跨会话任务/结果文件隔离、超时/断连、停止重启、会话删除/TTL、IPv6 发现地址和完整资源释放；client 测试同步通过，增加有界、best-effort session DELETE。S3 显式启用 client/server 的固件构建通过。未进行硬件/真实网络运行；standalone point 的完整分区/构建校验在收尾批次完成。

- 第十一批（P2 的 CLI）：删除 cap_cli，cli module 使用宿主显式注册的命令白名单，独立解析参数；回调接收专用 FILE 输出流，不修改进程 stdout。每次调用独占命令执行锁，输出限长、二进制编码、非零退出和取消均返回结构化结果；默认仅注册 version/memory 只读命令。交互式 UART CLI 保持独立。
- 第十一批验证：真实 Lua/runtime/stdio 的 ASan/UBSan 通过，覆盖引号和参数数量、白名单拒绝、字节输出、UTF-8 截断、限长、重入 busy、超时取消、元数据 OOM 后锁释放；启用 MCP client/server 与 CLI 的 S3 固件构建通过。

- 第十二批（P3 的 Agent 服务）：新增 claw_agent_service 和 agent.session Lua 接口；服务拥有会话授权记录、每次接受输入的回复路由 FIFO 和有界输出聚合。使用一个公平轮询 worker（每个 stream 每轮最多 8 个事件），替代每个 Session 一个 8 KiB 任务；service 不依赖 IM、router 或 Lua。应用事件桥同步维护 IM pending 状态，并通过不等待队列空位的发布入口输出事件。32 位大 ID 和 usage 计数保留十进制精度；模型/MCP 只可操作同 source/principal/parent-session 下本次进程内创建的会话，拒绝模型控制当前执行会话。
- 第十二批迁移：IM ingress 和 web catalog 删除 Agent JSON RPC，改用直接原生 API；/session 命令解析移入 IM 组件。旧 cap_agent 仅保留 Router 旧规则所需的临时 RPC 转换，原事件泵实现已删除；IM 全局绑定改为对象及临时 RPC 的最终删除继续在后续批次处理。
- 第十二批验证：真实 Lua/runtime/Agent service/应用桥 + Rust FFI/IM/router doubles 的 ASan/UBSan 通过，覆盖 FIFO 路由与提交失败、外部 stream 拒绝接管、后台回复不使用后续排队目标、完整输出与超限、响应发布竞态、回调重入、MCP/模型隔离、32 位 ID、VM 退出后继续执行、接收分配失败关闭排空、停止超时与重试。现有 catalog 持久化/分页/失败写入测试通过；启用 MCP 的 S3 固件构建通过。没有宣称真实 LLM/设备端会话执行已验证。

- 第十三批（P3 的 IM 会话所有权）：claw_im_session 改为应用持有的对象，显式注入 Agent service、catalog 和发布回调；移除 cursor/pending/catalog/Agent 依赖的全局状态与全局查找。应用保留原 claw_im NVS namespace 和二进制格式，pending/open 不做持久重放。Catalog 自身注入 Agent，应用事件桥负责删除绑定；未保存状态的 IM/catalog delete 返回错误并保留句柄。/session 识别和解析统一，命令输出采用拥有型完整字符串，固定有界的原生 UI 消息不再经过 4 KiB 桥。
- 第十三批验证：8 路并发新聊天只建一个会话、跨实例同聊天隔离、pending 回复优先与重启不重放、原格式恢复、陈旧 id 替换、NVS 写入失败/销毁重试、坏数据保留、打开失败后的删除回调重入、XML 包装/限长和超过 4 KiB 的完整会话列表测试通过；catalog 与 Agent/应用桥 ASan/UBSan 回归通过；启用 MCP 的 S3 构建通过。Gateway 和平台后端继续在后续批次迁移。

- 第十四批（P3 的 IM Gateway）：Gateway 改为应用持有的原生对象，移除对 claw_cap/cJSON 的依赖；复制平台元数据和 ops，借用后端句柄，显式启用/排空/注销。按 channel 控制一个在途发送，状态查询与入站回调同样计入借用计数，锁外回调并防止跨 Gateway 嵌套时自等待。旧 Router 所需的临时工具桥移入应用，五种平台暂通过已有生命周期调用 Gateway，后续批次继续移除这些平台的 capability 适配。
- 第十四批验证：生产 Gateway + 并发原生回调的 ASan/UBSan 通过，覆盖实例隔离、复制注册、64 KiB 完整消息、同频道 busy/跨频道并发、不支持媒体、停用/删除超时重试、入站和状态回调在途保护、嵌套重入。S3 同时启用 QQ/Feishu/Telegram/Wechat/Local 与 MCP client/server 的固件构建通过；平台协议和真实发送未在设备验证。

- 第十五批（P3 的 Lua IM）：新增 im module，消息/媒体直接调用原生 Gateway，会话查询/切换/命令直接调用 IM 对象。模型和 MCP 仅能使用宿主绑定的聊天，不能自行改绑；文件路径经过 runtime 授权，包括跨会话结果文件隔离。已知发送回执先于副作用分配，命令输出缓冲纳入 VM 预算；64 KiB 消息和完整会话列表不会静默截断。原生 select 现在先打开/验证会话，删除了单独 mark_open 接口；命令接收调用方预分配缓冲，过小缓冲在执行前拒绝。
- 第十五批验证：真实 Lua/Gateway/IM + NVS/Agent/网络 doubles 的 ASan/UBSan 通过，覆盖 40 KiB 文本、完整 512-session 命令输出、非法 UTF-8/NUL/选项拒绝、MODEL/MCP 权限、媒体路径隔离、32 位大 ID、取消/截止时间与同频道 busy、连续 Lua OOM 清理。Gateway 和 IM bindings 回归通过，S3 启用全部 IM 后端和 MCP 的固件构建通过。Gateway 已向后端传递取消和期限控制，但旧平台适配器的在途网络检查仍待后续原生平台迁移，不能把主机取消测试当作全部真实网络后端已验证。

- 第十六批（P3 的 Local/Web 后端）：删除 cap_im_local，新增 claw_im_local 原生对象，由应用 Gateway 所有者创建/停止/销毁；不再注册 capability group。Local/Web 与网络后端分为两个组件，避免本地 UI 依赖网络平台协议。全部出站调用经过 Gateway，回调替换在途拒绝、相同回调重复注册幂等；停止同时关闭两个频道准入，按一个超时预算排空。删除未被调用的旧 ingress formatter/direct-send 包装，消息和链接元数据完整传递，修复旧 256 字节链接副本截断。构建开关改为 APP_CLAW_IM_LOCAL，Web UI 接入原生回调。
- 第十六批验证：生产 Gateway/Local 对象的 ASan/UBSan 通过，覆盖两个实例隔离、两个频道并发、回调替换/自停止、超时后重试与重启、重复注册和容量不足的回滚、40 KiB 文本及 900 字节链接完整传递。S3 启用所有网络 IM 后端和 MCP 的完整构建通过；未进行浏览器/设备 WebSocket 联调。

- 第十七批（P3 的网络 IM 共用附件）：附件代码迁入 claw_im_platform，移除 cap_im_attachment 文件；URL authority/allowlist/redirect 校验迁入 claw_utils，HTTP/MCP 共用原有实现。附件路径只在 DATA 内构造，聊天/消息使用完整 64 位文件名 hash；扩展名不携带查询参数，Feishu 不再覆盖为未经路径约束的原文件名。下载/缓冲保存采用独占临时文件、刷盘和 rename，失败保留旧文件；下载默认 2 MiB/上限 16 MiB、头部 8 KiB、整体 30 秒、socket 最多 2 秒，拒绝重定向并检查完整响应。四个平台的共用写入/下载传入原子停止标记。
- 第十七批数据契约：附件元数据不超过 64 KiB，逐项检查 cJSON 分配，区分参数/超限/内存错误，平台不再把这些错误返回为成功；saved_at_ms 使用精确十进制字符串。历史附件及引用保留，新文件采用新的安全布局。这里只迁移共用附件路径，Feishu/Wechat 的私有下载与各平台连接/出站传输仍需在原生后端批次审计。
- 第十七批验证：真实文件/cJSON/Gateway 控制 + HTTP/时钟 doubles 的 ASan/UBSan 覆盖 query/路径边界、二进制完整落盘、HTTP 状态/不完整响应/被 SDK 吞掉的回调错误、限额/取消/期限、临时文件碰撞、真实文件大小限制导致的写入失败、同路径并发原子提交，以及 JSON 每处分配失败和精确时间戳。HTTP/search/storage/system 业务回归与真实 MCP SDK 客户端测试通过；启用全部网络 IM 后端和 MCP 的 S3 构建通过。不声明硬件掉电原子性或真实平台附件下载已验证。

- 第十八批（HTTP 取消核对）：直接核对当前 ESP-IDF 的 parser，确认 HTTP_EVENT_ON_DATA/HEADER 的错误返回不会中断传输。共用附件接收在取消、期限、写入失败或超限时主动关闭连接，过滤同步 DISCONNECTED 回调以避免递归；HTTP/MCP/图像分析已使用相同停止机制。主机测试要求在持续响应的检查点实际关闭连接，覆盖 SDK 忽略返回值及同步断开通知；附件 ASan/UBSan 与全 IM/MCP 的 S3 构建通过。仍以 SDK 回调和 socket timeout 为协作取消检查点。

- 第十九批（P3 的 Telegram 原生后端）：删除 cap_im_tg 源码/头文件及 capability 注册，claw_im_platform 新增独立 Telegram 对象，配置复制、Gateway 借用、任务和队列归实例所有。生命周期非阻塞互斥，停止先取消准入、协作取消并按同一等待预算排空；启动部分失败或停止超时保留资源，重试成功后才允许改 token/重启/删除。应用在 Agent/router 就绪后启动，Kconfig 改为 APP_CLAW_IM_TG，临时读取旧启用白名单以保留用户选择，待配置批次统一删除。
- 第十九批协议边界：JSON 响应 128 KiB、应用头部 8 KiB、每请求 30 秒协作期限/socket 最多 2 秒；共用有界 JSON 检查迁入 claw_utils，MCP 保留自己的 16 位 wire 上限。发送要求完整响应和 ok:true/result；长文本按 UTF-8 分片并在首错停止，不重试已发片段。媒体使用 2 KiB 堆缓冲流式上传，限制文件 16 MiB、caption 1,024 字节，读完响应再判定成功。入站 ID 转换先校验整数/精度，暂时准入失败不推进当前 offset；附件队列有界，停机丢弃未启动项，不持久重放。事件/附件时间戳使用墙钟。SDK 回调和分块是协作检查点，DNS/头部组装等阻塞阶段不能被这些检查抢占，不把它描述为硬实时截止保证。
- 第十九批验证：真实任务/文件/Gateway 的 ASan/UBSan 覆盖双实例隔离、启动部分失败、停止超时/重试、自停止拒绝、HTTP/JSON/UTF-8/深度/限长、逐处分配失败释放、40 KiB 消息/跨字符分片、分片首错、上传业务错误、精确大 ID、入站重试及附件落盘发布。HTTP/FreeRTOS 使用测试替身，未实际连接 Telegram。附件回归和真实 MCP SDK client/server 回归通过；全 IM/MCP 的 S3 固件构建通过，墙钟与文件名校验收尾改动的主机回归及再次构建也通过。

- 第二十批（P3 的网络 HTTP 复用）：把 Telegram 中已验证的 HTTP 接收/流式写入迁为 claw_im_platform 私有请求对象 im_http，Telegram 保留自己的响应语义、文本分片和 multipart 格式。请求对象拥有 SDK client、完整响应和 I/O 缓冲，集中处理头/体限额、粘性错误、主动断开、协作期限和完整 JSON 响应；流式写入严格核对声明长度，一次请求完成后不能追加写入。此对象只用于原生平台协议，不注册 Lua 工具或公共分发层。Telegram 的全部主机 ASan/UBSan 回归及全 IM/MCP 的 S3 固件构建通过；QQ 将复用该请求对象。

- 第二十一批（P3 的 QQ 原生后端）：删除 cap_im_qq 文件及注册，移入 claw_im_platform 的显式实例；APP_CLAW_IM_QQ 启用原生后端，删除只为 QQ 服务的 cap load CLI 入口。连接 worker 独占 SDK client，单独的连接对象拥有 WebSocket 分片和协议状态；宿主只发停止信号/等待，不再和 worker 竞争 SDK stop/destroy。SDK 阻塞销毁期间对象继续保留。访问令牌由独立互斥锁保护，调用拿到授权头副本；无效令牌使后续操作刷新缓存，不重放已失败的发送。
- 第二十一批协议边界：WebSocket 完整消息最多 64 KiB，支持 continuation 和 SDK 多事件分片，校验 offset/长度；控制消息不排在附件下载后，缺失心跳 ACK 触发重连。业务帧队列 8 条，停止不重放队列；ID/消息超长拒绝。每条消息最多处理 16 个附件，文件键加入序号以防同消息附件互相覆盖。出站按 1,500 字节 UTF-8 分片、首错停止；文件最多 16 MiB，以 3 KiB 原始块和约 4 KiB Base64 块直接输出 JSON，免去整文件多份副本；完整上传后才发媒体消息，最终响应校验非空 string id。Caption（含文件名标签）在上传前限为 1,500 字节。共用 HTTP 对象保留非 2xx 的有界 JSON 错误供协议判别，调用方统一释放。
- 第二十一批验证：生产对象/Gateway/文件及 SDK 实际 Base64 代码的 ASan/UBSan 覆盖双实例隔离、并发令牌刷新与发送、凭据切换、启动部分失败、延迟 SDK destroy 和停止重试、自停止拒绝、分片/乱序/超限、错误响应/令牌更新、40 KiB 消息、逐处分配失败、约 200 KiB 文件的分块编码完整性和单笔原生分配限额、取消、去重和同消息多附件路径。网络/SDK event task 仍为测试替身，不宣称实际 QQ 联网验证。Telegram 回归及全 IM/MCP S3 构建通过；响应 id 类型收尾改动的主机回归和再次固件构建也通过。

- 第二十二批（P3 的飞书 wire 边界）：按官方 SDK 的 protobuf 字段定义拆出原生不可变 frame 对象，独占完整输入和字段视图。帧上限 64 KiB、16 个唯一 header，key/value 为 31/255 字节；严格检查 varint 第十字节、32 位 size_t 窄化前的长度、required 字段、wire type、重复字段、NUL/UTF-8 和 int32 范围。64 位关联 ID 保持精确。回复替换 payload、保留其他全部 wire 字节（包括未知字段），按实际长度分配；删除旧 1 KiB 编码缓冲及任务栈上的大帧结构。旧后端临时接入新 codec，SDK 接收也先检查大小和 offset，断线释放未完成缓冲。
- 第二十二批验证：实际 codec 的 ASan/UBSan 覆盖独立 golden bytes、64 位最大值/大于 2^53 的 ID、60 KiB payload、空/缺失 header、畸形与溢出长度、重复/过量字段、分配失败和 20,000 组确定性变异输入；全 IM/MCP S3 固件构建通过。此批不声称完成飞书连接生命周期、WebSocket continuation 或平台多包合并，它们随下一阶段的原生后端迁移。

- 第二十三批（P3 的飞书 HTTP 服务）：删除旧后端中的 HTTP、token 缓存、发送和私有附件下载实现，接入原生 claw_im_feishu_api 对象。凭据不可变且复制，令牌互斥刷新/授权头按调用复制，宿主停止与父期限向请求传递；更换对象前由宿主排空调用。共用 im_http 的有界 JSON/完整响应/主动关闭机制，发送成功还要求 code:0 和非空 message_id。卡片只在发起网络请求前按大小选择，发送失败不再自动重发成文本；长文本按 1,800 字节分片、首错停止。媒体最多 16 MiB、2 KiB 堆块流式 multipart，读取完整上传响应并验证 key 后才发送媒体消息，整个操作共用 120 秒协作期限。
- 第二十三批附件契约：共用 download 改为 config/result，支持仅 HTTPS 的有界 Authorization，拒绝控制字符和重定向，MIME 去参数且超长/重复拒绝；失败仍可返回 HTTP status，但 size/MIME 仅成功后返回。飞书先原子落到独立 staging，再按安全路径和响应 MIME rename 到最终文件；文件键包含 resource_key，避免同 post 附件互相覆盖；失败保留旧最终文件，时间戳使用墙钟。平台 token 错误只影响下一次刷新，无自动重放。
- 第二十三批验证：真实 HTTP owner/cJSON/文件/互斥的 ASan/UBSan 覆盖 8 个并发取 token、双实例隔离、卡片/分片首错无重发、业务/HTTP/ID/TTL/超限/不完整响应、文本与媒体的逐处分配失败清理、约 200 KiB 流式内容逐字节核对及单笔分配上限、下载 URL 转义/鉴权/取消与旧文件保留。共用附件授权/头部错误回归、Telegram/QQ 主机回归通过，全 IM/MCP S3 构建及收尾改动再次构建通过；未实际连接飞书。旧连接/入站 formatter 的实例化与线程排空仍在下一批完成。

- 第二十四批（P3 的飞书原生后端）：删除 cap_im_feishu 源码/头文件/注册，APP_CLAW_IM_FEISHU 直接启用原生服务，应用持有实例并沿用临时旧启用白名单。每个实例拥有独立 Gateway 注册、HTTP service、消息队列和连接/入站 worker；凭据仅在完全排空后更换，失败启动或停止超时不能重启/删除。连接 worker 独占 SDK 创建/启动/发送/销毁，SDK 回调只做有界二进制及 continuation 组装和帧入队。codec/API 头移入 src 私有边界。
- 第二十四批协议/消息边界：SDK 分片和 protobuf 帧最多 64 KiB；平台 sum/seq 分包最多 16 个、最多 2 条并行未完成消息、每条 64 KiB/空闲 5 秒过期，支持乱序和一致重复分片。控制帧、心跳和 ACK 不依赖附件或 Gateway 入站回调完成；业务 JSON 进入 8 条易失队列后 ACK 200，格式/队列准入错误 ACK 500。停止丢弃未开始队列，64 项 worker 私有去重缓存抑制近期重投，不承诺持久或 exactly-once。post 先完整有界转换再产生副作用，保留样式/链接/代码块/媒体引用，最多 16 个不同附件，先文本后附件；下载失败不再把 JSON 元数据当作成功图片发布。
- 第二十四批验证：实际 worker/Gateway/codec/formatter/文件与独立 SDK event-thread double 的 ASan/UBSan 覆盖双实例隔离、对象逐处分配失败、启动部分失败、SDK start 失败、回调内 stop 拒绝、延迟 SDK destroy、stop 超时/重试、WebSocket continuation、多事件分片、乱序平台分包和重复消息、同 post 两图路径、队列满时 ACK 500、慢回调期间心跳继续、post 转换分配/附件超限失败。HTTP 和 codec 回归通过；全 IM/MCP S3 构建以及私有头边界/文档收尾后的再次构建通过。网络仍为替身，未实际连接飞书。

- 第二十五批（P3 的微信分块密码组件）：将既有 AES-128-ECB/PKCS#7 协议拆为原生实例，任意分块输入、最多 1 KiB sink 输出，状态大小与文件无关；明文最多 16 MiB，密文允许额外填充块。最后一个解密块在 finish 校验填充，任意错误要求调用方丢弃部分输出；检查取消/期限并在 delete 清除密钥和缓冲。严格校验定长 hex/规范 Base64，修复旧 decoded hex 无结束符读取、空密文越界和备用下载 URL 二次释放，移除共享静态密钥编码缓冲。旧后端暂用内存 sink，网络流式接入在后续迁移完成。
- 第二十五批验证：实际生产分块逻辑和 SDK Base64 的 ASan/UBSan，使用 OpenSSL AES driver double 对照独立整段参考与已知 AES 向量；覆盖空数据/块边界/约 200 KiB 文件/不同输入块、无结束符密钥/非规范编码、坏填充、限额、sink/分配/AES 错误及取消/期限。全 IM/MCP 的 S3 固件构建通过。不声称 ESP AES 外设或真实微信联网已验证。

- 第二十六批（P3 的微信有界 HTTP）：删除旧无限扩容接收与未检查 header 返回值的传输，接入单请求原生对象；HTTPS/无重定向、头部 8 KiB、响应默认 128 KiB/显式二进制上限 16 MiB 加填充块，sink 每次最多 2 KiB。严格核对声明上传长度与完整 2xx 响应，取消/超限/sink 错误主动断开，失败不交付响应所有权。请求期限默认 30 秒/最多 60 秒，显式长轮询允许相应 socket 等待，停止超时仍须保留 owner；未宣称硬实时取消。旧后端改用有界 JSON 解析，拒绝空 JSON/错误码类型异常并限制远端轮询参数，去除响应体和签名 URL 日志。
- 第二十六批验证：ASan/UBSan 覆盖约 200 KiB 完整字节、部分写入、预读、不完整响应、响应/头部限额、逐处分配失败、SDK/sink 错误、取消、父期限与长轮询配置；sink 模式最大单笔原生分配小于 8 KiB（SDK 为测试替身）。发现并修复共用 HTTP 对 chunked 尾部零字节完成读的误判，加入该场景并通过 Telegram/QQ/飞书 HTTP 回归。全 IM/MCP S3 固件构建通过；尚未替换微信整文件媒体适配及 QR 生命周期。

- 第二十七批（P3 的微信流式上传）：新增原生 upload 对象，拥有固定 2 KiB 文件缓冲、文件描述符、随机密钥和协商元数据。第一遍增量计算协议 MD5，协商后用同一描述符再次读取并直接加密写入 HTTP；删除旧整份明文/密文分配及错误路径泄漏。发送前核对大小，完成请求体前核对第二遍摘要；文件截短、增长或内容变化都失败，不重试已上传字节。最多 16 MiB 明文/一块额外填充，对象共享调用取消与最多 120 秒期限；只有完整 2xx 与 encrypted-param 才成功，最多 128 KiB 回复体分块丢弃。getuploadurl 的所有 JSON 分配逐项检查，图像消息仍是随后独立请求。
- 第二十七批验证：ASan/UBSan 使用实际文件/HTTP owner/cipher/SDK Base64 和 OpenSSL ROM/AES 替身，核对独立 MD5/加密参考、空文件/块边界/约 200 KiB 文件、部分读写、逐处分配/文件读取失败、文件变化、非普通文件/限额、取消/期限/回复错误以及 FD 清理；含非空 CDN 回复时最大单笔原生分配小于 8 KiB。密码组件回归通过，全 IM/MCP S3 固件构建通过。入站下载的整份缓冲仍在下一批替换。

- 第二十八批（P3 的微信流式下载）：删除旧完整下载/解密缓冲，HTTP 分块直接经密码对象写入 DATA 独占临时文件；完整响应、填充校验成功后才 flush/fsync/close/rename。明文默认 2 MiB/最多 16 MiB，wire 独立预留填充块，最多一次备用 GET 且共享 30 秒期限；写入、密码处理、限额和取消不重试，失败保留旧文件。共用 save_stream 封装同步 producer/writer 与粘性错误，原 buffer-save 复用同一路径。微信附件文件键含 item 序号，元数据保留原消息 ID 并使用墙钟；畸形密钥显式失败，最多 16 个媒体项，首个附件错误停止处理。
- 第二十八批验证：实际文件/HTTP/cipher/SDK Base64 的 ASan/UBSan 加 SDK/OpenSSL 替身，覆盖非对齐分块、空明文、块边界、约 200 KiB 明文/密文、坏填充、截断/不完整/状态错误、备用 GET 的共同期限、取消、逐处分配/AES 失败和路径/大小限制。验证旧文件保留、临时清理与最大单笔原生分配小于 8 KiB；共用附件文件操作回归及全 IM/MCP S3 固件构建通过。Wechat 的配置/上下文缓存、轮询和 QR 生命周期仍待实例化。

- 第二十九批（P3 的微信协议服务）：新增不可变凭据原生 API 对象，独立 HTTP 请求支持同时轮询和发送。文本预先校验 UTF-8/64 KiB 上限，按 4,000 字节分片、首错停止；复制的 chat context 最多 2 KiB。图片协商逐项检查 JSON 分配，验证 URL 后流式上传，再发送图片消息和 caption；整个发送共享父取消与最多 120 秒期限，无整次自动重试。响应必须是完整非空对象，出现的 ret/errcode/code 必须唯一且为数值零。轮询 cursor 最多 4 KiB，默认 35 秒加 5 秒请求余量。
- 第二十九批接线和验证：旧适配器的轮询/出站改用原生服务，配置与 context 读取持锁取副本；删除旧公开 send APIs，将 Gateway control 传至网络/文件操作。旧 160 字节 context cache 暂保留，超长显式拒绝、不截断，生命周期/QR 留待后续。ASan/UBSan 覆盖 40 KiB UTF-8 分片/首错、畸形和重复错误码、分配失败、凭据副本/双实例并发轮询发送、协商/上传/图片/caption 顺序及失败、取消与跨多个请求的同一 120 秒期限；全 IM/MCP S3 构建通过。

- 第三十批（P3 的微信扫码登录）：从旧 capability 拆出独立 QR 对象，由应用持有，消息后端未配置/停用仍可扫码。异步启动立即返回 starting，网络不持状态锁；强制刷新/取消递增代次，旧请求不得发布状态。凭据/ID/二维码字段严格检查类型、重复、长度和 UTF-8，QR GET 不附带 bot token；仅接受有效 HTTPS 节点。单码五分钟/最多三次/每码四次跳转，单次 35 秒轮询超时不直接判过期。终止共用一个等待预算，SDK 阻塞超时保留对象，重试排空后才能删除。保持 UI 显式保存配置流程，移除从未使用的 mark_persisted 回调。
- 第三十批验证：实际 worker/API/HTTP 的 ASan/UBSan 覆盖异步刷新/取消与迟到响应、幂等启动、任务/分配失败、停止超时后重试、过期/跳转/畸形凭据、鉴权头省略和双实例隔离；消息 API 回归通过。全 IM/MCP S3 固件构建通过，未连接真实微信。

- 第三十一批（P3 的微信原生后端）：删除整个 cap_im_platform，APP_CLAW_IM_WECHAT 直接启用应用持有的 messaging/QR 对象；协议、HTTP、密码和文件传输头收回组件私有边界。消息后端拥有 Gateway 注册、独立轮询/入站任务、8 条易失队列和互斥聊天缓存；停止共用一个预算，部分启动/超时必须先排空，完全停止才允许换配置/删除，换配置不停止 QR。IM skill 迁到 lua_module_im，改用 typed Lua API，移除 cap_groups 和旧分发示例。
- 第三十一批入站契约：每次最多 32 消息、每消息 64 项/16 附件，先完整校验再入队，文本最多 64 KiB 不截断。消息 ID 字符串保持精确、数字限安全整数；媒体 URL/key 先检查。有效消息入队后才推进 cursor，队列/分配失败保留 cursor，坏消息记录并跳过；64 项 chat/message 去重，文本先于附件，部分效果不重放，停止丢弃未开始队列。上下文单条 2 KiB、32 槽且总量 16 KiB，发送在锁内取副本、网络不持锁。
- 第三十一批验证：实际对象/任务/Gateway/解析/缓存/文件的 ASan/UBSan，协议调用使用替身，覆盖双实例、逐处创建失败、部分启动、停止超时/重试/回调自停止、配置变更、64 KiB/大 ID/坏字段、缓存配额/并发快照、阶段消息限流、满队列重投和慢附件期间继续轮询；API/QR/HTTP/密码/上传/下载回归通过。全 IM/MCP S3 固件构建通过，未连接真实微信。

- 第三十二批（P4 的 Rust Lua 工具接入）：删除 CapTool、CapabilityExecutor 和 claw_cap ABI，配置注入 runtime 与只读路由 resolver，固定注册常驻 lua_exec/run/jobs/stop；保留 Rust skill/subagent/conversation 工具。ToolInvocation 的可信 session/agent/turn 与模型 JSON 分离，子 Agent 的派发与排队 followup 继承来源、替换 agent ID；Lua context 补充十进制 agent_id。Rust skill 元数据与旧 C skill registry 接入不再读取 cap_groups。
- 第三十二批的异步所有权：runtime submit 成功后接管一次性完成回调，VM 清理后在锁外调用，回调期间 pin 住任务；Rust 在此时复制完整快照并使用原生 allocator 释放 buffer，不再经过 16 KiB 固定桥。future 丢弃会取消对应 job，接入/任务失败路径不转移回调所有权。lua_stop 固定调用当时的任务 ID，使用共享 SDK timer 异步等最多 10 秒，不占用 VM；timer 创建失败明确返回错误。用户 args 保留原始 JSON，交由 Lua codec 严格验证。
- 第三十二批的跨轮次修正：detached completion 保留原始 host context；其他 turn 正在执行时先排队，只有相同来源的完成才可一起交付。TURN_STARTED 的原保留字段改为 source_turn_id，原生服务按该 ID 恢复原回复路由，拒绝最近 chat 回退。新增异步解析应对 TURN_STARTED 的观测竞态；解析接入以 try-lock 避免“C session 操作持锁等 Rust，而 Rust 工具等该锁”的循环等待，等待和结果均有界。
- 第三十二批验证：原生 runtime/Agent service 的 ASan/UBSan，覆盖完成/错误/超时/取消/任务创建失败的回调所有权、重入读快照、32 个解析配额/期限/关闭清理与真实持锁竞争；Rust 工具测试覆盖取消、同步回调、49 KiB 无损桥接、身份注入/参数歧义拒绝、所有权与非阻塞停止/路由接入。Agent 集成验证两 session/多 turn/子 Agent 身份，以及后台在另一前台工具运行时完成。C/Rust 结构体逐字段 ABI 核对、public API snapshots/check.sh/harness.sh、四目标静态库、全 IM/MCP S3 固件、中英文文档对齐及 docs build 通过。未烧录或调用真实 LLM/平台；旧 C capability/router/config 适配仍待后续批次删除。

- 第三十三批（P5 的共用事件边界）：claw_event.h/.c 迁入 claw_utils，scheduler 和 IM session 删除对 router 的构建依赖；Lua IM 与对应主机测试不再借用 router include 路径。事件 clone 先验证所有定长字段的内部终止符/UTF-8、text/payload 各 64 KiB 上限和 session policy，再复制；校验/分配失败清空目标，禁止原地 clone，未知 policy 不再默认为 chat。这里只定义事件数据与内存所有权，发布权限仍由接收服务检查，source_cap 的协议迁移与 router 动作收敛在后续批次完成。
- 第三十三批验证：实际事件/UTF-8 实现的 ASan/UBSan 覆盖 64 KiB 完整字节和超限、所有定长字段不终止/坏 UTF-8、独立复制、逐处分配失败及未知 policy；scheduler、IM bindings 和 Lua IM 主机回归，全 IM/MCP S3 固件及中英文文档构建通过。

- 第三十四批（P5 的 Lua Router）：router 改为显式对象，删除全局发布入口、capability dispatch、内置 Agent／IM fallback 和 cap_router_mgr。规则只保留 run_script／emit_event／drop；完整动态 JSON CRUD、不可变快照、FAT .new/.bak 回滚与缺失文件恢复，损坏／旧格式文件不覆盖。原生事件元数据 source_cap 改为 source，共用严格事件 JSON codec 验证字段、UTF-8、重复键、有限数字和十进制 ID／时间戳。
- 第三十四批执行契约：有界队列、单 worker 顺序动作、不持状态锁执行 Lua／I/O，回调独立引用完成对象，取消等终态清理且 stop 超时保留对象。宿主上下文独立于事件元数据；Lua 发布继承身份／路由／期限，取消限定 source/principal/parent-session，已接受发布不自动撤回。原生 emit 八跳，Lua 转发继承期限。规则编辑仍是设备配置操作，不宣称隔离有配置修改权的调用者。
- 第三十四批应用迁移：新增 router Lua module，event_publisher 收敛为 publish(envelope) 并返回事件 ID；应用桥构造原生可信上下文，默认规则转为 SYSTEM 下的 agent_input／im_session_command／im_send 脚本，删除 last.* 跨动作结果链。旧 Console 自动化命令调用对象，规则读取取消固定 2/4 KiB 缓冲。受影响的规则文档／schema 和中英文指南已更新。
- 第三十四批验证：真实 Lua/runtime/router/bindings 的 ASan/UBSan 通过，覆盖在途快照与锁外 CRUD、队列满／作用域取消／purge／超时排空、FAT rename 失败回滚与坏文件保留、模板类型／未知引用／前缀边界／大 ID／限额、Lua 业务失败及 fail_open。Agent 应用桥、scheduler、IM bindings、Lua IM、事件 clone 回归通过；全 IM/MCP S3 固件、独立 router smoke 固件、文档构建／中英文行对齐通过。未烧录、未连接真实 LLM／IM。既有 DATA 旧规则／旧配置的离线迁移，以及其余 C capability 适配删除继续在下一批完成。

- 第三十五批（P6 的旧注册层删除）：删除剩余 cap_agent／cap_lua、整个 claw_cap 与 call_capability 组件，以及应用 capability 注册、HTTP capability 列表、旧 cap／ls 控制台命令、Skill cap_groups 字段。模块由应用直接注册，Lua 控制台直接使用原生 runtime；Kconfig 更名为 LUA_RUNTIME／EVENT_ROUTER，Rust 核心不再经旧适配。
- 第三十五批配置与界面：渠道 CSV 与 scheduler／time_sync／MCP server 开关独立于 Lua 模块选择，删除 LLM 可见组界面；禁用 MCP server 后 Lua 方法返回 unavailable。配置格式 2 只在全字段保存成功后提交；初始化保留旧／异常标记和凭据，不再 erase_all，读取不写默认值。旧配置暂停应用启动，Web 配置与 runtime_ready 状态仍可用。配置更新改为独立串行锁，网络等待不持读配置锁，并把大配置快照移至堆。
- 第三十五批验证：设置与服务选择的 ASan/UBSan 覆盖旧／损坏版本保留、部分保存失败、格式最后写入、非法字段无副作用；控制台测试验证 48 KiB 输出、先打印接入收据、精确 u64 日志序号、非法参数不执行。真实 MCP SDK/runtime 的主机回归及禁用服务测试通过；独立 Skill 测试固件和全 IM/MCP S3 固件编译通过；前端 build/typecheck、文档 build／双语对齐通过。未烧录；离线数据迁移、应用整体启动回滚／关闭以及旧 Agent CLI 直连路径继续在后续批次处理。

- 第三十六批（CLI 的 Agent 原生接入）：ask／ask_once／session／respond 全部调用 claw_agent_service，不再读取 Rust Session 流。应用事件桥支持注入有界观察者，控制台注册所有权后才 open，会话来源固定为宿主 console；CLI 事件由观察者接收，未认领的事件继续走 IM／router。控制台状态收拢到实例，关闭超时保留记录，只在关闭成功后删除临时会话。
- 第三十六批输出与并发：控制台邮箱复制完整输出和审批信息，由 REPL 任务打印，不在唯一的 Agent 消费者中等待串口。32 会话／16 事件／128 KiB 明确限额，超限为可见错误而非截断成功；接收失败请求取消，未完轮次阻止再次提交。输出标记 session／turn 与后台来源；使用 SDK 默认 stdin 行为，为后续整体 REPL 关闭保留中断路径。
- 第三十六批验证：实际 Agent service／应用桥／Lua bindings 的 ASan/UBSan 测试通过，覆盖 32 KiB 完整复制、有效空路由、控制台输出不进入 IM、审批转发与 respond、事件数量／字节限额、失败 open 可重试、关闭超时保留与排空。源码审计确认固件 C Session create/open/submit/receive 等调用只存在于原生服务实现。全 IM/MCP S3 固件编译以及中英文控制台文档 build／行对齐通过。未烧录、未调用真实 LLM。

- 第三十七批（应用生命周期与失败回滚）：应用持有 admission／cleanup 对象，启动前验证配置，大路径结构移到实例；任一步启动失败调用统一关闭，运行时标记只在全部就绪后设定。一个清理 worker 等待在途 HTTP／Launcher 请求，按依赖停止 UI、生产者、router、Agent 流和 Rust，再排空 Lua／Console 并删除借用关系；超时保留未释放对象与尚在执行的 worker，重复调用可等待／重试，不允许本次启动重新打开已关闭实例。
- 第三十七批 Console 与缓存：以显式 console 对象拥有 SDK console／stdio 和协作任务，创建／注册／task 失败均可清理，终端读取可取消，命令执行中 join 超时不销毁状态。CLI 删除在 Agent 观察者与 VM 排空之后；新增 Skill／App 缓存释放、Lua runtime owner 删除、音频 hub 的部分启动回收与协作 UI quiesce，文件和会话数据不删除。失败启动不再继续注册 Wi-Fi 命令而触发二次失败。
- 第三十七批外部请求：Web IM／Session、微信登录、Lua HTTP 路由使用静态路由描述与 admission lease，关闭或迁移暂停时返回 503；配置／文件入口继续可用。Launcher 回调同样计数，网络／SDK 等待不持配置读锁；清理使用同一个 deadline，阻塞 SDK 清理由 worker 保持所有权而不超时释放借用对象。
- 第三十七批验证：Console owner 与生命周期 ASan/UBSan 覆盖多处初始化失败、cleanup 失败保留句柄、任务创建失败、stdin 取消、在途命令超时／拒绝后续命令、未释放请求阻止回收、单 worker、重入拒绝和清理重试。Agent／router／MCP 真实实现主机回归与 Lua Console 回归通过；全 IM/MCP S3 固件、独立 Skill／App registry 测试固件编译通过；启动流程文档 build／中英文行对齐通过。未烧录；GUI／音频硬件路径尚未经实机运行，原生服务仍由各装配对象明确持有。

## 13 实施依据

当前实现的关键入口用于核对迁移，不作为迁移后的 API：

- [Lua runtime 生命周期和上下文](../../components/claw_modules/claw_lua_runtime/include/claw_lua_runtime.h)
- [应用启动顺序](../../application/edge_agent/main/app_runtime.c)
- [Lua 模块注册和配置](../../application/edge_agent/main/app_lua_modules.c)
- [原生 Lua 控制台](../../components/runtime/claw_lua_runtime/src/claw_lua_console.c)
- [JSON 值转换](../../components/lua_modules/lua_module_json/src/lua_module_json.c)
- [thread 的跨 VM 输出桥](../../components/lua_modules/lua_module_thread/src/thread_job.c)
- [thread 同步对象和限额](../../components/lua_modules/lua_module_thread/src/thread_sync.c)
- [Rust 四个 Lua 工具](../../agent-framework/crates/claw-cabi/src/lua_tools.rs)
- [Agent C 会话接口](../../agent-framework/crates/claw-cabi/include/claw_agent.h)
- [Agent 原生会话服务](../../components/claw_modules/claw_agent_service/README.md)
- [Agent Lua 接口](../../components/lua_modules/lua_module_agent/README.md)
- [IM session 原生状态服务](../../components/claw_modules/claw_im_session/src/claw_im_session.c)
- [Router 规则/动作结构](../../components/claw_modules/claw_event_router/include/claw_event_router.h)
- [Lua module 规范](../spec/lua-module-spec.md)
- [文档迁移要求](../docs.md)

删除旧源码时同步把这里的旧路径改为迁移提交引用或新实现入口，避免设计文档保留失效链接。

- 第三十八批（按变化更新配置）：按各渠道实际启用状态和凭据变化决定重连，CSV 顺序变化、其他服务／模块设置和 LLM 修改不再重连无关平台。LLM 检查器和 Rust API 只在相关设置变化时更新；非法 QQ 类型在任何连接变更前拒绝。恢复旧配置失败时关闭应用入口并保留资源等待清理。
- 第三十八批验证：真实装配代码配合平台替身的 ASan/UBSan 覆盖无关修改、等价渠道选择、单渠道重连、禁用、前置拒绝和失败恢复；配置持久化回归、全 IM/MCP S3 固件构建、文档构建／双语对齐通过。未连接真实 IM 服务。

- 第三十九批（离线升级）：新增无凭据的 `/api/config/migration` 只读导出；缺失／空旧选择分别处理，不猜测启用所有平台。HTTP 设置拒绝所有过长字段，避免迁移选择被截断。`tools/lua_migration` 的 prepare 在独立目录生成补丁、哈希清单和报告，调用实际固件 router／scheduler 解析器及同版本 Lua 语法解析器；未知组、动态加载／分发、旧脚本、未知持久化格式和非标准结果链阻止安装。
- 第三十九批数据策略：标准 Agent 输入、消息和 `/session` 的 last.output 链转换为类型化脚本；已知 Skill 组元数据删除。所有旧定时任务禁用，旧 cap_sched NVS 原样保留在升级备份，不自动重置并重跑任务；重新启用属于审阅计数之后的新尝试。Agent schema-1 清理旧组／旧可见性覆盖，保留其他 Rust 覆盖和未知完成状态提醒，报告中标记旧未完成调用已中断；已核对原生恢复不重放调用，所以无需改写历史或给新工具生成执行请求。
- 第三十九批安装：离线 install 校验输入和产物哈希，修改前备份所有变化文件并写日志，原子替换后逐项记录；restore 覆盖替换完成但日志未写的情况，拒绝覆盖新修改。内存／历史／会话文件不做无关改写；配置补丁不含凭据，DATA 安装完成后才提交格式 2。工具不刷写 NVS／设备或自动重启。
- 第三十九批验证：9 个迁移测试通过，覆盖真实解析器拒绝、Lua 语法／动态 require、未知组／格式、源数据和历史保留、结果链、在途调用、篡改／过期目标、符号链接、未记日志替换的恢复；配置导出 ASan/UBSan 回归、全 IM/MCP S3 固件、文档构建／双语对齐通过。尚未执行真实设备迁移、真实断电或外部服务测试。

- 第四十批（固件脚本闭环）：App Store 改用 `http.request` 的结构化状态／响应和 `app.publish/remove`；定时任务 Skill 改用 `router.add/remove`、`scheduler.add` 和内置 IM 脚本。发布结果不确定时保留已安装 App 文件，不自动撤销可能成功的发布。修正目录创建在嵌套 DATA 根下的行为；失败不重试请求。
- 第四十批脚本环境：受限 VM 下删除示例／测试对 debug.traceback、io.open 的依赖，`runtime.context().script_path` 提供当前文件 VM 的宿主路径，App Store／HTTP demo 用它解析本包资源。三个固件 Skill 移至 SYSTEM；更新创作／下载／计划 Skill 与 Lua 作业文档、生成索引和 Rust Skill golden；补全设置页的 agent／router／im 模块信息。
- 第四十批迁移增强：只对与已知旧固件源码 SHA-256 完全匹配的 61 个脚本／Skill 源版本使用已审阅替换，不改写自定义程序。报告单列替换项；仍对所有输出执行真实解析器检查。
- 第四十批验证：结构化调度／App Store 失败测试和 runtime business ASan/UBSan 通过，覆盖脚本路径／inline 区别、发布未知结果保留、无重试和调度失败清理；142 个 Lua 源文件语法验证通过。旧版完整 DATA 种子与旧默认 router 成功迁移到 SD 根，10 个迁移测试、Skill builder、Rust Skill golden、全 IM/MCP S3 固件和双语文档构建通过；未操作真实硬件或服务商。

- 第四十一批（会话边界与状态语义）：IM catalog 加载拒绝小数／非有限／越界 Session ID 和活动序号，序号保持 JSON 精确整数上限；达到上限时在变更前失败。拒绝尾随垃圾和嵌入 NUL 的目录 JSON，不覆盖坏数据。出站任意 Lua 流程成功只记为 processed，不再把动作完成冒充为消息已发送。
- 第四十一批验证：catalog 的 ASan/UBSan 回归包含小数、无穷大、整数上界及保留失败文件；全 IM/MCP S3 构建、文档构建／双语对齐通过。没有新增远端送达确认保证。

### 批次 42：独立应用与音频原生测试入口

- MCP point 分离只读 SYSTEM 与可写 DATA，包装脚本、模块库和生成文档进入 SYSTEM 镜像；DATA 挂载失败不再自动格式化。更新分区与默认服务配置，删除旧 capability Kconfig。
- 音频 smoke firmware 使用真实 audio hub 和 Lua 对象 API，仅替换板级 codec 查询/I/O；跨任务统计使用原子计数，WAV 校验通过 storage 模块。测试依赖锁定主固件已验证的 codec 1.6.2 / board manager 0.6.2 ABI，避免无界版本选择拉入 2.0 beta。
- 验证：S3 DevKit MCP point 与 audio_smoke_test 独立 `idf.py build` 均通过；音频测试跳过无物理板配置的 board-manager 生成预检。未烧录、未执行 Unity 菜单测试、未进行实际音频或 MCP 网络交互。

### 批次 43：现行文档与模块清单

- 站点从 reference-cap 改为 reference-lua；重写具体业务接口、原生服务归属、Agent/Skill/Memory 边界、模块开发指南与项目目录，逐项列出仓库全部 Lua 组件及其纯 Lua 库。旧菜单、FAQ 和源码链接同步更新。
- 文档明确四个固件 Lua 工具与 Rust 框架工具的边界、独立服务生命周期、只读 SYSTEM、结果引用和各层内存上限、事件与可信身份分离，以及异步接受/部分成功/禁止盲目重放。
- 历史 Rust 迁移报告及早期设计记录保留为历史，增加已被替代的标记；原生 runtime README 删除临时 capability adapter 的过期说明。
- 验证：中英逐行对齐零错误零警告，站点 90 页构建通过；现行页面的 LinkToSource 路径均存在。未报告未经测量的 token、延迟或峰值 RAM 收益。

### 批次 44：启动时保留持久数据与 CI 路径

- edge_agent 与 MCP point 的 NVS 初始化失败改为记录原因并停止启动，不再因旧版本或页面耗尽自动擦除整个 NVS；初始化在应用状态分配前完成。
- edge_agent 的 flash DATA 挂载失败不再自动格式化；首装需有效 storage 镜像，只有成功挂载后才补充缺失的恢复种子。早期故障没有可用设置 HTTP 服务，文档区分此状态与已挂载后的配置迁移暂停。
- GitLab 删除已不存在的 capability 组件变化规则，模拟器触发路径改为 claw_lua_runtime。
- 验证：全 IM/MCP/CLI S3 主固件与独立 MCP point 编译通过，双语文档对齐/构建与 CI YAML 解析通过。未执行破坏性 NVS/文件系统实机故障注入。

## 14 实施完成与验证范围

代码迁移已完成；第 2 节保留最初的拆分设计，实际公开接口以各组件 README 和 header 为准。运行时实现位于 `claw_lua_runtime`；Agent 会话控制位于 `claw_agent_service`；应用按现有 `app_claw` 文件职责注入句柄和管理服务，不新增通用 registry。离线迁移工具最终位置为 `tools/lua_migration/`。现行站点目录为 `reference-lua/`、`reference-core/native-services`、`reference-project/skills-and-modules`。

### 批次 45：最终回归与归档审查

- 修正音频 smoke fixture 对异步 mixer 的观察：在检查 codec 写入计数前进行最多 500 ms、可响应取消的等待，不将队列接受误认为已经输出。
- 34 组原生/模块/应用宿主回归全部通过，覆盖 runtime/JSON/thread、Agent、IM 全平台/Gateway/session、router、scheduler、time、MCP、CLI、生命周期与组合脚本。另有配置持久化回归、10 个离线迁移测试和 Skill builder 测试通过。
- 143 个仓库 Lua 脚本通过同版本 Lua 32-bit 语法解析；最后修改的音频 harness 单独复验通过。
- Rust `check.sh`、`harness.sh`、`update-public-api-snapshots.sh` 通过，公共 API snapshots 无差异。四个 esp32s3/c5/p4/s31 归档的全部七个 Lua runtime 导入与当前 C ABI 声明一致，均无旧 capability 导入；Rust 生产代码自第 32 批归档更新后未再变更。
- S3 DevKit 全 IM 后端、MCP client/server、CLI 主固件及独立 MCP point 构建通过；音频 smoke firmware 按原生 hub/codec seam 单独构建。此前独立 router、thread、Skill、App registry 测试应用构建记录见对应批次。
- 设置前端 build/typecheck、90 页双语站点构建、双语逐行对齐、现行源码链接检查与 GitLab YAML 解析通过。

### 发布前仍需设备/外部环境验证

- 本次没有烧录或操作用户设备，没有真实 IM/MCP/LLM 服务调用，没有执行音频 Unity 菜单或物理外设测试。需在目标板验证启动/停止、网络断连和原生 SDK 取消、display/audio 资源释放、PSRAM/SD 存储路径。
- 离线迁移和故障恢复使用真实解析器及故障注入测试验证；没有进行真实掉电或对用户 NVS/DATA 安装迁移。安装顺序和回滚条件以 `tools/lua_migration/README.md` 为准。
- Web 模拟器缺少本机 Emscripten 环境，未声称完成该目标构建。源码/CI 路径已移除旧依赖。
- VM、日志、结果文件、网络响应和服务原生分配都有各自的边界；VM 预算不代表固件峰值总内存。硬件媒体、TLS/SDK 内存和阻塞取消仍需实机测量。
- 四个固件工具和按需模块文档已实现；整个任务的 token、往返数、完成率、耗时和峰值内存尚未对外部模型/设备作 A/B 测量，因此不报告节省比例，也不把静态 schema 数量当成实测收益。
