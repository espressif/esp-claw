/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "test_mocks.h"

#include <stdatomic.h>
#include <stdlib.h>

#include "claw_task.h"
#include "esp_err.h"

typedef struct {
    TaskFunction_t fn;
    void *arg;
} task_trampoline_t;

static atomic_bool s_task_active;
static atomic_bool s_fail_next;
static atomic_int s_active_tasks;

BaseType_t __real_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out);
void __real_claw_task_delete(TaskHandle_t task);
const char *__real_esp_err_to_name(esp_err_t err);

void mock_task_set_active(bool active)
{
    atomic_store(&s_task_active, active);
    if (!active) {
        atomic_store(&s_fail_next, false);
    }
}

unsigned mock_active_tasks(void)
{
    return (unsigned)atomic_load(&s_active_tasks);
}

void mock_fail_next_task(void)
{
    atomic_store(&s_fail_next, true);
}

static void task_entry(void *arg)
{
    task_trampoline_t trampoline = *(task_trampoline_t *)arg;
    free(arg);
    arg = NULL;
    trampoline.fn(trampoline.arg);
}

BaseType_t __wrap_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    if (!atomic_load(&s_task_active)) {
        return __real_claw_task_create(config, fn, arg, out);
    }
    if (atomic_exchange(&s_fail_next, false)) {
        return 0;
    }
    task_trampoline_t *trampoline = malloc(sizeof(*trampoline));
    if (!trampoline) {
        return 0;
    }
    trampoline->fn = fn;
    trampoline->arg = arg;
    atomic_fetch_add(&s_active_tasks, 1);
    BaseType_t ok = __real_claw_task_create(config, task_entry, trampoline, out);
    if (ok != pdPASS) {
        atomic_fetch_sub(&s_active_tasks, 1);
        free(trampoline);
        trampoline = NULL;
    }
    return ok;
}

void __wrap_claw_task_delete(TaskHandle_t task)
{
    if (!atomic_load(&s_task_active)) {
        __real_claw_task_delete(task);
        return;
    }
    atomic_fetch_sub(&s_active_tasks, 1);
    __real_claw_task_delete(task);
}

const char *__wrap_esp_err_to_name(esp_err_t err)
{
    if (!atomic_load(&s_task_active)) {
        return __real_esp_err_to_name(err);
    }
    return err == ESP_OK ? "ESP_OK" : "injected failure";
}
