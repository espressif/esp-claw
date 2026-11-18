# ESP-Claw 架构

这里维护当前固件的 LikeC4 全系统架构，也包含已实施的 EventRouter 重构。共享组件在 `model/` 中只定义一次，`views/` 展开消息、接纳、取消、存储和源码归属；源码锚点相对仓库根目录。

## 运行与检查

环境：Node.js 24.x、pnpm 11.5.0、LikeC4 1.60.0。

```bash
cd pages/architecture
corepack pnpm install --frozen-lockfile
corepack pnpm validate
corepack pnpm build
corepack pnpm dev
```

开发地址为 `http://127.0.0.1:5175`。`corepack pnpm preview` 查看静态构建，地址以启动日志为准。

## 阅读入口

| 视图 | 内容 |
| --- | --- |
| `index` | IM、事件入口、Router、Agent、Lua 五个运行职责 |
| `message_flow` / `runtime` | 默认 IM 往返与 Agent 执行 |
| `agent_admission` | 异步接纳回执与 Session 流读取 |
| `router_concurrency` | 同 key 保序、跨 key 推进及执行限制 |
| `router_cancellation` / `lifecycle` | 局部取消与整个应用关停的不同顺序 |
| `router_rule_update` | 调用方同步规则事务与 revision |
| `router_delivery` | 独立结果线程、可信回调与 Catalog 写盘 |
| `web_im` / `web_im_details` / `web_im_output` | Web IM 提交、Catalog 通知和 web 后端通知 |
| `automation_sources` | Scheduler、启动与显式事件发布 |
| `storage` / `ownership` | 存储位置与源码职责 |
| `component_dependencies` | 主要组件的源码组合与选定直接构建依赖（CMake / 组件清单） |
| `build_pipeline` | 固件、SYSTEM 与 DATA 初始镜像 |

`component_dependencies` 用嵌套框表示源码组合，虚线箭头从依赖方指向被依赖方；每条依赖的 `metadata.source` 指向声明它的 `CMakeLists.txt` 或 `idf_component.yml`。该图省略 SDK、公共工具与各 Lua 模块共有的 `claw_lua_runtime` 依赖；Router 到 Lua Runtime 的 job 依赖单独保留。`agent-framework` 按一个 IDF 组件折叠，点击可查看 Rust 执行细节。应用通过回调连接 Router、Agent 和 IM，不据此添加反向构建依赖；可选 UI 是否引入取决于配置。

## 实现边界

- `agent_host` 在每次 `OUTPUT_END` 交付此前聚合的文本，保留原 turn 的回复目标；一次 turn 可包含多次输出。应用桥仍构造 `claw_event_t` 和 payload JSON，公开 Router 发布接口复制借用的事件与可信上下文。
- Router 默认规则使用原生 `agent_input`、`im_send`，只对真正需要脚本的动作创建 Lua Job。默认不发送前置“处理中”提示，普通输入和输出不创建转发 Job；Agent 自己的 Lua 工具和 `/session` 脚本仍保留。
- `event_publisher.publish()` 与原生 `emit_event` 共用可信因果深度及原始期限；Router 创建的 Lua Job 继承下一跳，循环发布不能重置八跳限制。
- Router 在 DATA 主文件和备份缺失时读取 SYSTEM 恢复种子并持久化；Scheduler 定义缺失时只把 SYSTEM 种子加载到内存，管理修改时才保存定义。运行检查点位于 NVS。
- 默认结果回调在独立结果线程校验原生来源、Session、request 与根事件身份后更新 Catalog 或回填 Scheduler。写盘不阻塞协调线程；回调信封仍计入额度。持久会话入站的 Catalog `note` 仍在入口同步写盘。
- Web IM 输入经 HTTP / Catalog 与平台 IM 共用应用 Router 入口，保留所选 Session 并关联待响应请求。Catalog change 和 Gateway 的 web 后端 outbound 都能触发 `sessions.changed`；通知后浏览器读取 Session 历史。`OUTPUT_END` 在应用事件桥中先发布 Router 事件，不直接通知 Catalog。
- 局部 Router stop 可以在后端仍在执行时设置取消标志并等待真实完成。应用关停则先停止并排空 Gateway 入站、发送与回调，成功后才停止 Router；任何阶段超时都会保留对象及依赖。

## EventRouter 六阶段交付记录

| 阶段 | 已实施内容 |
| --- | --- |
| 1 | 可挂起的事件执行状态机；真实完成回填活动槽 |
| 2 | Gateway 内置有界异步发送与原生 `im_send` |
| 3 | 非阻塞 Agent C ABI / host 提交与原生 `agent_input` |
| 4 | 原生默认规则、标量模板编译与显式迁移工具 |
| 5 | 按可信 key 并发，限制事件、快照与发送额度 |
| 6 | 规则 revision、旧快照保留及停止时事务排空 |

代码依据包括 [Router 状态机](../../components/lua_modules/lua_module_router/src/router_execution.c)、[Agent host](../../components/runtime/agent_host/src/agent_host.c)、[IM Gateway](../../components/lua_modules/lua_module_im/src/claw_im_gateway.c) 和 [规则事务](../../components/lua_modules/lua_module_router/src/router_rules.c)。

恢复种子不会覆盖已有用户规则。通过 [迁移工具](../../tools/router_native_migration.py) 生成候选后，使用 `router.snapshot()` 读取当前 revision，再通过 `router.replace(candidate, snapshot.revision)` 应用；回退也需要重新读取 revision。普通转发 Job 的减少不等同实机延迟或内存收益，性能仍需在相同板卡与网络条件下测量。

## EventRouter 隔离与回执修复

- 取消与过期队列项独立回收；结果回调使用单独有界线程。
- Gateway 默认四个 worker 跨平台推进，平台内发送和回调保持顺序。
- `router.result(id)` 查询默认 32 条内存终态回执；近期重复 ID 拒绝，重启清空。
- Scheduler 以路由动作结果累计成功，重启后的不确定在途操作记为错误；Agent 输入完成仅指接纳。
- Agent 输出未接纳时保留原缓冲重试，已接纳操作不自动重放。
- 原生动作对实际目标取得 FIFO 租约，可信 lane 支持独立触发器。
- `--remove-working-reply` 为已有默认提示规则生成显式迁移候选，保留定制规则。

未接纳原生动作保留快照和期限并让出执行槽，`stats().parked` 单独计数，状态预先计入额度。Router 使用 Gateway try-admission，不把慢平台待发送请求留在活动槽。`max_active_events=1` 限制一个活动动作；未接纳重试仍可让出槽给其他 key。
