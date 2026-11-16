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
| `router_delivery` | 协调线程上的结果回调、Catalog 同步写盘 |
| `web_im` / `web_im_details` / `web_im_output` | Web IM 提交、Catalog 通知和 web 后端通知 |
| `automation_sources` | Scheduler、启动与显式事件发布 |
| `storage` / `ownership` | 存储位置与源码职责 |
| `build_pipeline` | 固件、SYSTEM 与 DATA 初始镜像 |

## 实现边界

- `agent_host` 在每次 `OUTPUT_END` 交付此前聚合的文本，保留原 turn 的回复目标；一次 turn 可包含多次输出。应用桥仍构造 `claw_event_t` 和 payload JSON，公开 Router 发布接口复制借用的事件与可信上下文。
- Router 默认规则使用原生 `agent_input`、`im_send`，只对真正需要脚本的动作创建 Lua Job。普通文本示例的“处理中”、Agent 输入和一次输出省去了三个转发 Job；Agent 自己的 Lua 工具和 `/session` 脚本仍保留。
- `event_publisher.publish()` 继承宿主身份和期限，但公共发布入口从 `hops = 0` 开始；只有 Router 原生 `emit_event` 继承并递增父事件的 hops。Lua 重发的链路不能套用同一跳数限制。
- Router 在 DATA 主文件和备份缺失时读取 SYSTEM 恢复种子并持久化；Scheduler 定义缺失时只把 SYSTEM 种子加载到内存，管理修改时才保存定义。运行检查点位于 NVS。
- 默认 Agent 出站结果回调在 Router 协调线程同步更新 Catalog，包含序列化、`fsync` 与文件替换，返回前会阻塞其他 key。持久会话入站的 Catalog `note` 也会同步写盘；规则事务移出协调循环不代表消息路径没有 I/O。
- Web IM 输入经 HTTP / Catalog 直接提交 Agent。Catalog change 和 Gateway 的 web 后端 outbound 都能触发 `sessions.changed`；通知后浏览器读取 Session 历史。`OUTPUT_END` 在应用事件桥中先发布 Router 事件，不直接通知 Catalog。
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
