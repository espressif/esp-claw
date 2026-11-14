# 实现归属收敛

基线：`0e54b42c`。保留现有 Lua API、执行身份、取消、资源上限及原生服务生命周期；消除无调用组件和固件 Skill 的 C/Rust 双层目录实现。

## 最终归属

| 原实现 | 目标 |
| --- | --- |
| `claw_http`、`claw_endpoint` | 删除；仍被图像理解测试使用的平台桩归该测试拥有 |
| `claw_agent_service` | `components/runtime/agent_host`；负责设备 Session stream、调用者归属和回复关联，Rust 保持 Agent 核心唯一拥有者 |
| `claw_lua_runtime`、`claw_utils` | 分别归入 `components/runtime/`、`components/foundation/` 的共享运行设施 |
| IM gateway/platform/local/session | `lua_module_im/src/` 内按职责组织，不再作为四个独立 IDF 组件 |
| Event router | `lua_module_router/src/`；保留原生规则、队列和工作线程 |
| Scheduler | `lua_module_scheduler/src/`；保留原生定义、持久化和 tick 生命周期 |
| MCP server | `lua_module_mcp_server/src/`；保留原生 HTTP 服务和客户端会话 |
| Time sync | `lua_module_system/src/`；保留原生 SNTP 服务 |
| C Skill registry 与 legacy Rust adapter | 删除；Rust `claw-skill` 拥有目录、文档校验和读取；包管理、CLI 与 Lua 入口使用统一接口 |

应用仍负责创建、启动、停止、销毁长期服务。原生头文件不要求调用方持有 Lua VM；模块可见性开关不改变原生服务启停。合并 IDF 组件时保持 Kconfig 条件，防止禁用绑定时误删原生服务，或默认引入可选平台。

## 批次

1. 删除无生产调用的 HTTP/endpoint 组件，迁出测试桩。
2. 收敛原生组件归属，更新构建、测试、迁移器和文档路径；共享基础设施保持无业务反向依赖。
3. 统一 Rust Skill 目录与包接口，移除 legacy feature/adapter、C 注册表及旧会话激活状态接口；同步四个平台 Rust 归档。
4. 完成回归、独立应用构建、中英文文档和架构模型同步，记录验证范围。

## 验收

- 不存在旧 `components/claw_modules` 组件树及生产依赖；历史文档中的旧路径明确作为历史记录。
- Rust Agent 不再通过 `use_legacy_skill` 调回 C 注册表；目录与文档语义只有一个实现。
- Lua、CLI、应用生命周期和独立测试应用保持有效；只读 SYSTEM、DATA 优先、错误保留、结果归属、无自动重放语义不退化。
- Rust 公共 API、harness、四个归档、宿主回归、S3 全配置固件与独立应用构建通过；文档和现有 LikeC4 模型与代码一致。
- 本轮开始时存在的用户改动单独保留，不作为本轮提交的既有内容。

## 进度

- 审计确认 `claw_http`/`claw_endpoint` 无仓库内生产调用；图像理解测试依赖的桩已迁入自身测试目录。
- 第一批验证：图像理解宿主回归通过；S3 全 IM/MCP/CLI 固件构建通过。删除不影响生产链接。

- 第二批：原生业务实现已归入对应 Lua 模块，Agent host/runtime/utils 归入共享基础设施（现为 `runtime/`、`foundation/`）。33 组宿主回归（修正迁移后的路径后全部通过）、C/Rust ABI 布局检查及 S3 全配置固件构建通过。

- 第三批：`78f21d0a` 统一 Rust Skill 目录与包服务，移除 C 注册表、legacy feature/adapter 和旧会话激活状态路径。Agent、CLI、Lua 共用一份注册表，发布/删除直接更新现有投影。四个平台归档与公共 API 快照同批提交。
- ESP-IDF 的目录删除使用最多 32 层的堆上遍历，避免标准库 `remove_dir_all` 引入缺失的 `lstat`；宿主测试覆盖嵌套删除、深度限制和符号链接不跟随。
- 最终验证：`check.sh`、`harness.sh`、公共 API 快照、7 项 Skill 包/边界测试、3 项文件树测试、C/Rust ABI 布局检查通过；构建镜像中的 18 个 Skill 使用 Rust 成功扫描与激活。
- S3 主固件（IM/MCP/CLI 全配置）、独立 MCP 应用、router 与 thread 测试应用构建通过。归档审计确认 esp32s3/esp32c5/esp32p4/esp32s31 均提供共享 Skill ABI，且没有旧 C Skill/capability 符号；两个固件构建使用最终 S3 归档。
- 10 项离线迁移回归、中英文文档行对齐检查、90 页文档构建、现有 LikeC4 模型校验与构建通过。
- 本轮未烧录设备或验证实际网络平台。用户原有 `.gitignore`、架构指南增补、项目页架构章节及未提交的 `pages/architecture` 草稿分别保留；架构草稿中的实现归属和 Skill 数据流已同步，未将整个草稿纳入本轮提交。
- 最终规范核对补齐 `metadata` 的类型边界：允许缺省，拒绝显式 null、数组和标量；校验失败保留原快照。
