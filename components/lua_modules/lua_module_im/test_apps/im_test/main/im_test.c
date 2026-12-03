/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "im_test.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>

#include "claw_agent_double.h"
#include "claw_test_runner.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "unity.h"

#define IM_TEST_TASK_STACK 8192

static const im_test_agent_ops_t *s_agent;
static atomic_bool s_fail_commit;

esp_err_t __wrap_agent_host_session_create(agent_host_handle_t host, const claw_execution_context_t *ctx,
                                           claw_agent_session_persistence_t persistence, uint32_t *out_id)
{
    assert(s_agent && s_agent->create && host && ctx);
    return s_agent->create(host, persistence, out_id);
}

esp_err_t __wrap_agent_host_session_open(agent_host_handle_t host, const claw_execution_context_t *ctx, uint32_t id)
{
    assert(s_agent && s_agent->open && host && ctx);
    return s_agent->open(host, ctx, id);
}

esp_err_t __wrap_agent_host_session_delete(agent_host_handle_t host, const claw_execution_context_t *ctx, uint32_t id)
{
    assert(s_agent && s_agent->remove && host && ctx);
    return s_agent->remove(host, id);
}

esp_err_t __wrap_agent_host_session_list(agent_host_handle_t host, const claw_execution_context_t *ctx,
                                         uint32_t *ids, size_t capacity, size_t *count)
{
    assert(s_agent && s_agent->list && host && ctx);
    return s_agent->list(host, ids, capacity, count);
}

esp_err_t __real_nvs_commit(nvs_handle_t handle);
esp_err_t __wrap_nvs_commit(nvs_handle_t handle)
{
    return atomic_load(&s_fail_commit) ? ESP_FAIL : __real_nvs_commit(handle);
}

void claw_test_case_setup(void)
{
    s_agent = NULL;
    atomic_store(&s_fail_commit, false);
    claw_agent_double_reset();
    // Every case starts from empty bindings; erase also deinitializes a mounted partition.
    TEST_ASSERT_EQUAL(ESP_OK, nvs_flash_erase());
    TEST_ASSERT_EQUAL(ESP_OK, nvs_flash_init());
}

void claw_test_case_teardown(void)
{
    s_agent = NULL;
    atomic_store(&s_fail_commit, false);
    TEST_ASSERT_EQUAL(ESP_OK, nvs_flash_deinit());
}

void im_test_set_agent(const im_test_agent_ops_t *ops)
{
    s_agent = ops;
}

void im_test_fail_nvs_commit(bool fail)
{
    atomic_store(&s_fail_commit, fail);
}

void im_test_join_path(char *out, const char *name)
{
    TEST_ASSERT(snprintf(out, IM_TEST_PATH_BYTES, "%s/%s", claw_test_runner_root(), name) < IM_TEST_PATH_BYTES);
}

void im_test_sleep_ms(uint32_t ms)
{
    TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks ? ticks : 1);
}

static void task_entry(void *arg)
{
    im_test_task_t *task = arg;
    task->run(task->arg);
    xSemaphoreGive(task->done);
    vTaskDelete(NULL);
}

void im_test_task_start(im_test_task_t *task, void (*run)(void *arg), void *arg)
{
    task->run = run;
    task->arg = arg;
    task->done = xSemaphoreCreateBinaryStatic(&task->done_storage);
    TEST_ASSERT_NOT_NULL(task->done);
    TEST_ASSERT_EQUAL(pdPASS, xTaskCreate(task_entry, "im_test", IM_TEST_TASK_STACK, task, uxTaskPriorityGet(NULL), NULL));
}

void im_test_task_join(im_test_task_t *task)
{
    TEST_ASSERT_EQUAL(pdTRUE, xSemaphoreTake(task->done, portMAX_DELAY));
    vSemaphoreDelete(task->done);
    task->done = NULL;
}
