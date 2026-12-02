/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdatomic.h>
#include <unistd.h>
#include "claw_task.h"
#include "esp_timer.h"
#include "test_task_probe.h"

#define TEST_TASK_POLL_US 1000

static atomic_bool s_fail_next;
static atomic_uint s_created, s_active, s_last_stack;

BaseType_t __real_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out);
void __real_claw_task_delete(TaskHandle_t task);

BaseType_t __wrap_claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    atomic_store(&s_last_stack, config ? config->stack_size : 0);
    if (atomic_exchange(&s_fail_next, false)) {
        return errCOULD_NOT_ALLOCATE_REQUIRED_MEMORY;
    }
    // Count before the worker can run and delete itself.
    atomic_fetch_add(&s_active, 1);
    BaseType_t result = __real_claw_task_create(config, fn, arg, out);
    if (result == pdPASS) {
        atomic_fetch_add(&s_created, 1);
    } else {
        atomic_fetch_sub(&s_active, 1);
    }
    return result;
}

void __wrap_claw_task_delete(TaskHandle_t task)
{
    if (!task) {
        atomic_fetch_sub(&s_active, 1);
    }
    __real_claw_task_delete(task);
}

void test_task_fail_next(void)
{
    atomic_store(&s_fail_next, true);
}

unsigned test_task_created(void)
{
    return atomic_load(&s_created);
}

uint32_t test_task_last_stack_size(void)
{
    return atomic_load(&s_last_stack);
}

bool test_task_wait_idle(uint32_t timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (atomic_load(&s_active) && esp_timer_get_time() < deadline) {
        usleep(TEST_TASK_POLL_US);
    }
    return !atomic_load(&s_active);
}
