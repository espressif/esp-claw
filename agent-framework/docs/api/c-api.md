# C API

C API 位于 [`crates/claw-cabi/include/claw_agent.h`](../../crates/claw-cabi/include/claw_agent.h)。它是 ESP-IDF 应用访问 Rust Agent Runtime 的唯一公开 ABI。

## 生命周期

```text
claw_agent_init
  -> claw_agent_link_api (可选/可重复)
  -> claw_agent_start
  -> Session operations
  -> claw_agent_stop
  -> claw_agent_deinit
```

| API | blocking | 作用 |
| --- | --- | --- |
| `claw_agent_init` | 是 | 构造 stopped Runtime、恢复状态、注册固定 Lua Tools |
| `claw_agent_link_api` | 是 | 绑定或替换某个 purpose 的 LLM API |
| `claw_agent_start` | 是 | 激活 tools 并开放 Session API |
| `claw_agent_stop` | 是 | 停用 tools，保留 Runtime/Sessions/bindings |
| `claw_agent_deinit` | 是 | 释放全局 Runtime |

Lifecycle 应由应用中的单一 owner 串行管理。不要从 ISR 调用这些函数；它们会分配内存、使用锁、文件系统和 worker。

## 初始化

```c
#include "claw_agent.h"
#include "agent_host.h"

static esp_err_t resolve_tool_route(void *ctx, uint32_t session, uint32_t turn,
                                    claw_agent_tool_route_cb_t callback, void *callback_ctx)
{
    return agent_host_resolve_route(ctx, session, turn, callback, callback_ctx);
}

/* lua_runtime and agent_service are already created by the application owner. */
claw_agent_config_t config = {
    .api_key = NULL,
    .backend_type = NULL,
    .model = NULL,
    .base_url = NULL,
    .persistence_dir = "/data/agent",
    .skills_root_dir = "/data/skills",
    .system_skills_root_dir = "/system/skills",
    .data_root_dir = "/data",
    .lua_runtime = lua_runtime,
    .resolve_tool_route = resolve_tool_route,
    .tool_route_ctx = agent_service,
    .lua_exec_yield_ms = CONFIG_APP_LUA_EXEC_YIELD_MS,
};

ESP_ERROR_CHECK(claw_agent_init(&config));

claw_agent_api_config_t api = {
    .api_key = "...",
    .backend_type = "openai_compatible",
    .model = "...",
    .base_url = "https://example.com/v1",
};

ESP_ERROR_CHECK(claw_agent_link_api(
    &api,
    CLAW_AGENT_API_PURPOSE_ROOT_AGENT,
    true));
ESP_ERROR_CHECK(claw_agent_start());
```

初始四个 API 字段必须“全部有效”或“全部为空”。`persistence_dir` 必须存在语义且字符串有效；Skill roots 可为 `NULL`。

输入字符串只在调用期间借用，Runtime 会按需要复制。调用方仍负责原始配置 buffer 的正常生命周期直到函数返回。

`lua_runtime`、`resolve_tool_route` 和 `tool_route_ctx` 必填。服务句柄由应用持有，必须活到 Agent 释放且所有路由/完成回调结束之后。先停止 Agent，再停止 Lua runtime 并排空任务回调，最后释放这些服务。

路由 resolver 接收宿主分配的 session/turn，不能从模型参数推导身份。接入必须非阻塞，锁忙返回 `ESP_ERR_NOT_FINISHED` 让 Rust 异步重试，整个解析共享 2 秒期限。返回 `ESP_OK` 时接管 callback 的一次调用义务，允许同步调用；其他返回值不能调用 callback。route 只在 callback 期间借用，Rust 会复制。单 turn 同步调用方（如语音委托）可在 `claw_agent_tool_route_t.disable_tool_yield` 设为 `true`，强制 `lua_exec` 等待完成而不转后台。原生 Agent service 最多保留 128 条近期路由、32 个待解析请求，等待新 turn 的最长窗口为 2 秒；未知、关闭或已淘汰的路由失败，不能套用最近一次 chat。

`claw_agent_config_t.lua_exec_yield_ms` 控制 `lua_exec` 的默认前台等待毫秒数；`0` 表示禁用自动转后台，等待完成。等待人工操作审批期间会自动抑制前台 yield，防止 turn 结束撤回审批。

固件业务工具只有常驻的 `shell`、`lua_exec`、`lua_run`、`lua_jobs`。前台执行和后台完成均通过 Lua job 完成通知驱动 future；不使用通用 C capability 分发或固定大小输出拷贝。Rust 内部的 skill、subagent、conversation 工具继续由框架负责。

## Session API

| API | 行为 |
| --- | --- |
| `session_create` | 创建 persistent 或 ephemeral numeric ID |
| `session_list` | 获取 live IDs；容量不足返回所需 count |
| `session_open` | 打开唯一 event stream |
| `session_read_history` | 一次查询返回受字节预算限制的 JSON 页，使用 `claw_agent_history_free` 释放 |
| `session_submit` | 将普通输入加入 FIFO |
| `session_input_begin` | 非阻塞提交输入；通过 `claw_agent_input_mode_t` 指定 `APPEND`（不中断追加）、`INTERRUPT`（中断后追加）或 `RESPOND`（回答挂起请求） |
| `session_input_poll` | 轮询 `session_input_begin` 返回的操作回执直到进入终态 |
| `session_input_cancel` | 在 actor 接受前请求取消挂起的异步输入 |
| `session_respond` | 回答当前 `INPUT_REQUESTED` |
| `session_interrupt` | 协作式中断前台 Turn |
| `session_cancel` | 取消前后台工作 |
| `session_receive` | 每次接收一个 event，可 timeout/non-blocking |
| `session_close` | 关闭 stream，保留 Session ID |
| `session_delete` | 删除 Session state |

`session_id` 必须非零。Create、open、submit 等操作只能在 started Runtime 上执行。

历史查询通过同一个 Runtime worker 与提交操作串行执行，不占用 Session 事件流，也不改写日志或索引。`before` 是不包含在返回页内的可见消息序号，零表示最新页。`limit` 为 1 到 50。字节上限包括结尾 NUL，超限返回 `ESP_ERR_INVALID_SIZE`，内存不足返回 `ESP_ERR_NO_MEM`。`claw_agent_session_read_history` 成功后须保持字符串原样并调用 `claw_agent_history_free` 恰好释放一次，失败时输出指针为 NULL。

返回的 JSON 对象包含 `messages`（元素含 `seq`、`role`、`text`，其中 `role` 取值为 `user`、`assistant`、`tool_continuation`）、`total`、`has_more`、`next_before` 与 `run_state`（`running` 或 `idle`）。

## 接收事件

```c
uint32_t session_id = 0;
ESP_ERROR_CHECK(claw_agent_session_create(
    CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
    &session_id));
ESP_ERROR_CHECK(claw_agent_session_open(session_id));
ESP_ERROR_CHECK(claw_agent_session_submit(session_id, "hello"));

bool closed = false;
while (!closed) {
    claw_agent_event_t event = {0};
    esp_err_t err = claw_agent_session_receive(session_id, &event, 1000);
    if (err == ESP_ERR_TIMEOUT) {
        continue;
    }
    ESP_ERROR_CHECK(err);

    switch (event.kind) {
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
        printf("%s", event.data.text_delta.text);
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:
        /* Save request_id and call session_respond from the input path. */
        break;
    case CLAW_AGENT_EVENT_KIND_CLOSED:
        closed = true;
        break;
    default:
        break;
    }

    claw_agent_event_free(&event);
}
```

### Event ownership

- `kind` 是 union tag，只能读取对应 member。
- `receive == ESP_OK` 后 event 中的 owned strings 由 C 调用方暂时持有。
- 每个成功 event 必须 exactly once 调用 `claw_agent_event_free`。
- Free 后 event 被重置，任何内部字符串指针都失效。
- 忽略的 delta、boundary 和 error event 也必须 free。
- 不要复制 struct 后分别 free 两个副本。

## Event 顺序

一次普通 Turn 的核心顺序：

```text
TURN_STARTED
  ITERATION_STARTED
    REASONING_DELTA* / REASONING_END
    OUTPUT_DELTA* / OUTPUT_END
    TOOL_STARTED* / TOOL_RESULT* / TOOL_CALLS_END
  ITERATION_ENDED
TURN_ENDED
```

`TURN_ENDED` 不关闭 Session stream。调用方应继续读取后续 user Turn 或 detached completion；`CLOSED` 才是 terminal。

`TURN_STARTED.source_turn_id` 为后台完成的原始 turn，普通用户输入或没有来源时为 0。后台任务在其他 turn 执行期间完成会先排队，不能把其结果注入另一轮输入的上下文。

`CLAW_AGENT_EVENT_KIND_TOOL_RESULT` 携带 `data.tool_result`（含 `call` 完整 provider ID/name/arguments JSON、`ok`、`background` 状态标记以及最多 192 字节的 UTF-8 `summary` 预览）。`background == true` 表示任务已受理并在后台继续执行，尚未完成。

`USAGE` 只在 `cache_profile` feature 下存在，未报告的 counter 使用 `UINT64_MAX`。

## Respond

普通工具审批收到 `INPUT_REQUESTED` 后，将用户原始答复交给会话。

```c
uint32_t request_id = event.data.input_requested.request_id;
ESP_ERROR_CHECK(claw_agent_session_respond(
    session_id,
    request_id,
    user_reply));
```

`CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL` 表示运行中的工具正在等待一次实际操作的授权。展示 `tool_call.name` 和 `arguments_json`，用户明确同意后提交 `allow <请求编号>`，其余答复视为拒绝。收到 `INPUT_WITHDRAWN` 时撤下 `withdrawn_request_id` 对应的提示。

Request ID 只对当前等待点有效。重复、过期或属于其他 Session 的 ID 返回 invalid state。

## Thread 与 ISR

- ABI 内部保护全局 Runtime 状态，但应用仍应让 init/start/stop/deinit 有单一 lifecycle owner。
- 一个打开的 Session stream 只能有一个 consumer；不要让两个 task 并发 `receive` 同一 Session。
- `session_receive` 是唯一带显式 timeout 的阻塞 API；`timeout_ms == 0` 为 non-blocking poll。
- Submit/interrupt/cancel 表示命令被 worker 接受，不表示 Turn 已经终止；继续消费事件确认结果。
- 所有 API 都不适合 ISR：可能锁、分配、调度或访问持久化。

## 错误码

| 错误 | 常见原因 |
| --- | --- |
| `ESP_ERR_INVALID_ARG` | NULL、零 ID、非 UTF-8、未知 enum、部分 API config |
| `ESP_ERR_INVALID_STATE` | Runtime 未启动/重复初始化、stale request、重复 open |
| `ESP_ERR_NOT_FOUND` | Session 不存在或未打开 |
| `ESP_ERR_INVALID_SIZE` | `session_list` buffer 不足 |
| `ESP_ERR_TIMEOUT` | receive 在时间内无 event |
| `ESP_FAIL` | Tool lifecycle、调度、分配或内部错误 |

函数返回值与 event stream error 都要处理。同步返回 `ESP_OK` 只表示命令已接受，异步执行仍可能产生 `ERROR` event。

## 原生 Session service 集成

ESP-Claw 产品固件由 `agent_host` 持有 Session 的原生控制与 stream 消费权，脚本通过 `require("agent")` 操作：

- C 系统使用 typed service API，Lua 模块调用同一服务。
- service 独占它打开的 Session event stream。
- output delta 聚合到 `OUTPUT_END` 再进入 Event Router。
- route/correlation 与 user Turn FIFO 对齐。

使用 service 后，其他代码不能再直接消费同一个 stream。上面的底层 receive 示例只适用于自行拥有该 stream 与路由记录的宿主。

## ABI 兼容

`claw_agent.h`、`claw-cabi` features 和 `.a.zst` 必须同步。修改 struct、enum 或 union 后：

1. 更新 C/Rust 转换与测试。
2. 更新本页和 header comments。
3. 重建四个 target archives。
4. 运行 `./build-idf-staticlib.sh --check`。
5. 构建至少一个固件 target。

## Shared Skill service

The runtime owns one Rust Skill registry. `claw_agent_skills_reload`,
`claw_agent_skills_list` and `claw_agent_skills_catalog` read or refresh the same
catalog used by every Agent. `claw_agent_skill_document` returns the expanded
activation document. Read buffers include a trailing NUL; insufficient space
returns `ESP_ERR_INVALID_SIZE` without truncating a successful result.

`claw_agent_skill_publish` validates an already staged DATA package and refreshes
the shared catalog. `claw_agent_skill_remove` removes it and refreshes once,
including SYSTEM fallback for duplicate ids. SYSTEM is never writable. An error
can follow partial removal: callers must not automatically replay mutations.
Concurrent registry updates return `ESP_ERR_TIMEOUT` (busy). Document and output
limits are 64 KiB, with at most 64 catalog entries. The registry is initialized
and released with the runtime; no separate C Skill initialization is needed.
