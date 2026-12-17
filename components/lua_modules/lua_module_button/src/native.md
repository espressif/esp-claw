# 按键原生实现

`lua_module_button` 通过 `CLAW_LUA_MODULE_DEFINE` 无状态注册模块 `button`，不新增 ESP-IDF 组件，也不持有常驻后台任务或跨 VM 全局状态。物理按键驱动与核心调度均封装在组件内部，由 `src/lua_module_button.c`、`src/button_core.c`、`src/backends/` 与 `src/linux/` 协同实现。

## 模块边界与结构

- **核心引擎（`src/button_core.c` / `src/button_core.h`）**：管理 per-VM 上下文、设备组与逻辑按键状态、定时任务串行调用、`espressif/button` 事件订阅与按需注销、以及每 watcher 独立环形缓冲队列。
- **后端层（`src/backends/`）**：通过统一的打开与清理入口接入 `board`、`gpio`、`adc`、`matrix` 与测试用 `mock` 后端，各自负责参数校验、硬件租约申请以及构造 `iot_button` 设备句柄。
- **Lua 绑定层（`src/lua_module_button.c`）**：暴露模块入口与 `button.handle` / `button.watcher` metatable，校验配置字段、构造纯值事件表，并将内部错误码映射为 Lua 异常或结构化运行错误。
- **Linux 宿主替身（`src/linux/`）**：在 `IDF_TARGET=linux` 构建时跳过托管依赖 `espressif/button`，使用基于 `esp_timer` 的兼容状态机模拟消抖、连击、长按与重复计数。

## 所有权与生命周期

每个 Lua VM 在 `LUA_REGISTRYINDEX` 中通过静态键维护独立的 `btn_context_t`，记录该 VM 下打开的设备组链表（`open_key_count`）与活跃 watcher 链表（`watcher_count`），上限分别由 `CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM` 和 `CONFIG_LUA_MODULE_BUTTON_MAX_WATCHERS_PER_VM` 约束。

设备组（`btn_group_t`）由句柄引用计数 `ref_count` 管理，`btn_group_close()` 幂等关闭底层设备并释放 `claw_lua_hw_lease_t`，`__gc` 触发 `btn_group_unref()` 释放最后内存；设备组与 watcher 均通过 `claw_lua_guard_attach()` 挂载到 VM 生命周期，退出时按 LIFO 自动清理。外部硬件后端通过 `claw_lua_hw_claim()` / `claw_lua_hw_claim_gpio()` 在 `claw_hw_registry` 申请跨 Job 互斥租约（板载设备同样以设备名申请独占租约，但关闭时仅注销本模块回调而不反初始化板级共享设备），任意一步失败即回滚已初始化句柄与部分租约，冲突时返回 `busy`。

`button.wait()` 与 `btn:wait()` 内部创建临时 watcher 后立即通过 `push_watcher_ud()` 锚定到 Lua 栈，确保即使在阻塞等待期间因 Job 取消或超时触发长跳转中断，Lua GC 也能确定性销毁临时 watcher，避免泄漏。

## 并发与定时串行化

`espressif/button` 驱动扫描与事件回调均运行在 `ESP_TIMER_TASK` 上下文。核心层通过 `claw_lua_hw_timer_call()` 将 `iot_button_get_key_level()`、`iot_button_set_param()`、回调同步以及 `iot_button_delete()` 全部串行投递到 `ESP_TIMER_TASK` 执行，消除定时器与 Lua 任务之间的并发竞争；`set_timing()` 更新 `long_press_ms` 时同步重新挂接 `BUTTON_LONG_PRESS_START` 与 `BUTTON_LONG_PRESS_UP` 回调以使新阈值立即生效。

针对 `espressif/button` 在传入非空 `event_args` 调用 `iot_button_unregister_cb()` 时存在数组越界读取的问题，核心层在同步或关闭时统一以 `event_args = NULL` 注销对应事件类型下的全部回调，并仅在需要多档长按或指定 `multi_clicks` 时按当前订阅掩码全量重建槽位回调。

定时器回调 `btn_timer_event_cb()` 仅在临界区/互斥锁内组装纯值 `claw_button_event_t`（携带单调序号 `seq` 与时间戳）并按掩码及设备过滤列表写入匹配的 watcher 队列，随后在锁外批量唤醒等待中的 waker，禁止在回调内分配堆内存或调用 Lua。

## 队列、背压与多路复用

每个 watcher 拥有独立的环形事件数组（容量范围 4..64，默认 `CONFIG_LUA_MODULE_BUTTON_DEFAULT_QUEUE_SIZE`），在 `portMUX_TYPE`（Linux 下为 FreeRTOS mutex）保护下与 `claw_lua_wait_ops_t` 集成，使 `wait.any()` 可同时精确监听多个 `watcher` 与定时器而不发生跨键误唤醒。

当 watcher 队列满时启用分级背压策略：

- 若新事件为 `long_press_hold` 且队尾为同一按键的 `long_press_hold`，原地覆盖更新队尾条目并递增 `dropped`；
- 若新事件为关键状态转换（除 `long_press_hold` 与 `press_repeat` 之外的事件），优先从队列头部寻找并移除最旧的可丢弃事件（`long_press_hold` 或 `press_repeat`）以保留完整按压/点击序列，找不到时再丢弃队首事件；
- 其他可丢弃事件在满队时直接覆盖最旧队首项。每次合并或淘汰均累加至 `watcher:stats().dropped`。

watcher 关闭时先从 `ctx->watchers` 链表摘除并标记 `closed`，再唤醒在途等待者并按需注销已无订阅者的底层事件；已关闭的 watcher 调用 `next()` 返回 `nil, { code = "closed" }`。

## 后端实现与构建配置

- **`board` 后端**：在定义 `CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT` 且存在 `esp_board_manager_includes.h` 时枚举 `g_esp_board_devices` 中类型为 `"button"` 的设备；对 `adc_multi` 设备自动按标签展开为 `<device>.<label>`（缺省按索引展开）并支持整组或单键名打开。
- **`gpio` 后端**：封装 `iot_button_new_gpio_device()`，支持 `active_level`、`pull`（`auto` / `none`）、`power_save` 以及芯片支持时的 `hys_filter` 硬件滞回滤波。
- **`adc` 后端**：受 `CONFIG_LUA_MODULE_BUTTON_BACKEND_ADC` 控制（芯片且支持 ADC 时默认开启），按 ADC unit 与 channel 申请租约并创建阶梯阈值按键组。
- **`matrix` 后端**：受 `CONFIG_LUA_MODULE_BUTTON_BACKEND_MATRIX` 控制（默认关闭），为行列引脚申请组合租约并按 `rows * cols` 动态创建逻辑键。
- **`mock` 后端**：受 `CONFIG_LUA_MODULE_BUTTON_ENABLE_MOCK` 控制（默认关闭），仅用于自动化测试注入虚拟按键电平，不绑定物理引脚。

Lua API 使用说明见 [button 模块文档](../README.md)，自动化测试见 [测试应用](../test_apps/button_test/main/test_button.c)。
