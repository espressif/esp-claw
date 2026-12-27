/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "system_internal.h"
#include <string.h>
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lauxlib.h"
#include "sdkconfig.h"

#define SYSTEM_TASK_SNAPSHOT_RESERVE 4
#define SYSTEM_CPU_DEFAULT_WINDOW_MS 500
#define SYSTEM_CPU_MAX_WINDOW_MS 60000
#define SYSTEM_CPU_STATS (CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS && configUSE_TRACE_FACILITY == 1)

#if SYSTEM_CPU_STATS && portNUM_PROCESSORS > 1
#include "esp_ipc.h"
#endif

#if configUSE_TRACE_FACILITY == 1
#if !CONFIG_FREERTOS_SMP && configNUM_CORES > 1
#include "esp_private/freertos_idf_additions_priv.h"
#endif

static const char *system_task_state_name(eTaskState state)
{
    switch (state) {
    case eRunning:
        return "running";
    case eReady:
        return "ready";
    case eBlocked:
        return "blocked";
    case eSuspended:
        return "suspended";
    case eDeleted:
        return "deleted";
    case eInvalid:
    default:
        return "invalid";
    }
}

// Pushes the snapshot buffer as userdata so the Lua GC owns it on every error path.
static TaskStatus_t *system_task_snapshot(lua_State *L, UBaseType_t *count, void *total)
{
    UBaseType_t capacity = uxTaskGetNumberOfTasks() + SYSTEM_TASK_SNAPSHOT_RESERVE;
    size_t status_size = (size_t)capacity * sizeof(TaskStatus_t);
    TaskStatus_t *tasks = lua_newuserdatauv(L, status_size + (size_t)capacity * configMAX_TASK_NAME_LEN, 0);
    char (*names)[configMAX_TASK_NAME_LEN] = (void *)((uint8_t *)tasks + status_size);

    // Keep the same protection as uxTaskGetSystemState until all borrowed TCB names are copied.
    // Do not call Lua, heap, logging, or blocking APIs while the lock is held (may longjmp or deadlock).
#if !CONFIG_FREERTOS_SMP && configNUM_CORES > 1
    prvTakeKernelLock();
#else
    vTaskSuspendAll();
#endif
    *count = uxTaskGetSystemState(tasks, capacity, total);
    for (UBaseType_t i = 0; i < *count; i++) {
        const char *name = tasks[i].pcTaskName ? tasks[i].pcTaskName : "";
        size_t length = strnlen(name, configMAX_TASK_NAME_LEN - 1);
        memcpy(names[i], name, length);
        names[i][length] = '\0';
        tasks[i].pcTaskName = names[i];
    }
#if !CONFIG_FREERTOS_SMP && configNUM_CORES > 1
    prvReleaseKernelLock();
#else
    (void)xTaskResumeAll();
#endif
    return tasks;
}

static void system_push_task(lua_State *L, const TaskStatus_t *task)
{
    lua_createtable(L, 0, 7);
    system_set_text(L, "name", task->pcTaskName ? task->pcTaskName : "");
    system_set_text(L, "state", system_task_state_name(task->eCurrentState));
    system_set_count(L, "priority", task->uxCurrentPriority);
    system_set_count(L, "base_priority", task->uxBasePriority);
    system_set_count(L, "stack_free_bytes", (uint64_t)task->usStackHighWaterMark * sizeof(StackType_t));
#if configTASKLIST_INCLUDE_COREID == 1
    if (task->xCoreID != tskNO_AFFINITY) {
        system_set_count(L, "core", (uint64_t)task->xCoreID);
    }
#endif
}

static int system_tasks(lua_State *L)
{
    UBaseType_t count = 0;
    TaskStatus_t *tasks = system_task_snapshot(L, &count, NULL);
    claw_lua_json_new_array(L);
    for (UBaseType_t i = 0; i < count; i++) {
        system_push_task(L, &tasks[i]);
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_remove(L, -2);
    return 1;
}

#if SYSTEM_CPU_STATS
#if portNUM_PROCESSORS > 1
static void system_cpu_noop(void *arg)
{
    (void)arg;
}
#endif

// Run time is only credited on a context switch; preempt every core so a fully idle core is not read as busy.
static TaskStatus_t *system_task_sample(lua_State *L, UBaseType_t *count, configRUN_TIME_COUNTER_TYPE *total)
{
#if portNUM_PROCESSORS > 1
    for (BaseType_t core = 0; core < portNUM_PROCESSORS; ++core) {
        (void)esp_ipc_call_blocking(core, system_cpu_noop, NULL);
    }
#endif
    return system_task_snapshot(L, count, total);
}

// Run time each task gained since the earlier sample; a task created meanwhile counts from zero.
static configRUN_TIME_COUNTER_TYPE system_task_delta(const TaskStatus_t *task, const TaskStatus_t *before, UBaseType_t before_count)
{
    for (UBaseType_t i = 0; i < before_count; ++i) {
        // A deleted task's handle can be reused within the window; the task number tells the instances apart.
        if (before[i].xHandle == task->xHandle && before[i].xTaskNumber == task->xTaskNumber) {
            return task->ulRunTimeCounter - before[i].ulRunTimeCounter;
        }
    }
    return task->ulRunTimeCounter;
}

static lua_Number system_percent(configRUN_TIME_COUNTER_TYPE part, configRUN_TIME_COUNTER_TYPE whole)
{
    return part >= whole ? 100 : (lua_Number)part * 100 / (lua_Number)whole;
}

static int system_cpu(lua_State *L)
{
    uint32_t window_ms = system_opt_field(L, 1, "window_ms", SYSTEM_CPU_DEFAULT_WINDOW_MS, SYSTEM_CPU_MAX_WINDOW_MS);
    luaL_argcheck(L, window_ms > 0, 1, "window_ms must be positive");
    configRUN_TIME_COUNTER_TYPE total_before = 0, total_after = 0;
    UBaseType_t before_count = 0, after_count = 0;
    TaskStatus_t *before = system_task_sample(L, &before_count, &total_before);
    claw_lua_sleep_ms(L, window_ms);
    TaskStatus_t *after = system_task_sample(L, &after_count, &total_after);
    configRUN_TIME_COUNTER_TYPE elapsed = total_after - total_before;
    if (elapsed == 0) {
        return claw_lua_module_error(L, "unsupported", "run time counter did not advance");
    }
    lua_createtable(L, 0, 4);
    system_set_count(L, "window_ms", window_ms);
    configRUN_TIME_COUNTER_TYPE idle[portNUM_PROCESSORS] = {0};
    claw_lua_json_new_array(L);
    for (UBaseType_t i = 0; i < after_count; i++) {
        configRUN_TIME_COUNTER_TYPE delta = system_task_delta(&after[i], before, before_count);
        for (BaseType_t core = 0; core < portNUM_PROCESSORS; ++core) {
            if (after[i].xHandle == xTaskGetIdleTaskHandleForCore(core)) {
                idle[core] = delta;
            }
        }
        system_push_task(L, &after[i]);
        lua_pushnumber(L, system_percent(delta, elapsed));
        lua_setfield(L, -2, "cpu_percent");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "tasks");
    lua_createtable(L, portNUM_PROCESSORS, 0);
    lua_Number sum = 0;
    for (BaseType_t core = 0; core < portNUM_PROCESSORS; ++core) {
        lua_Number busy = 100 - system_percent(idle[core], elapsed);
        sum += busy;
        lua_pushnumber(L, busy);
        lua_rawseti(L, -2, core + 1);
    }
    lua_setfield(L, -2, "cores");
    lua_pushnumber(L, sum / portNUM_PROCESSORS);
    lua_setfield(L, -2, "usage_percent");
    return 1;
}
#endif
#endif

void system_add_tasks(lua_State *L)
{
#if configUSE_TRACE_FACILITY == 1
    lua_pushcfunction(L, system_tasks);
    lua_setfield(L, -2, "tasks");
#if SYSTEM_CPU_STATS
    lua_pushcfunction(L, system_cpu);
    lua_setfield(L, -2, "cpu");
#endif
#else
    (void)L;
#endif
}
