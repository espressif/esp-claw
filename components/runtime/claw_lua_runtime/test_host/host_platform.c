/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real host threads/time for the production runtime; only platform glue is faked.
#include "claw_task.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <time.h>

typedef struct {
    TaskFunction_t function;
    void *arg;
} host_task_t;
static atomic_uint s_random = 100;
static atomic_bool s_fail_task;
static atomic_int_fast64_t s_time_offset;

void host_fail_next_task(void)
{
    atomic_store(&s_fail_task, true);
}

int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000 + atomic_load(&s_time_offset);
}

void host_advance_time(int64_t us)
{
    atomic_fetch_add(&s_time_offset, us);
}

uint32_t esp_random(void)
{
    return atomic_fetch_add(&s_random, 1);
}

static void *host_task_main(void *arg)
{
    host_task_t task = *(host_task_t *)arg;
    free(arg);
    task.function(task.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *config, TaskFunction_t function, void *arg, TaskHandle_t *out)
{
    (void)config; (void)out;
    if (atomic_exchange(&s_fail_task, false)) {
        return 0;
    }
    host_task_t *task = malloc(sizeof(*task));
    if (!task) {
        return 0;
    }
    task->function = function; task->arg = arg;
    pthread_t thread;
    if (pthread_create(&thread, NULL, host_task_main, task)) {
        free(task);
        return 0;
    }
    pthread_detach(thread);
    return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    (void)task;
    pthread_exit(NULL);
}

// Hardware dispatch is ESP-specific. VM/job tests do not create SDK objects.
#include "../src/claw_lua_internal.h"
esp_err_t claw_lua_hw_dispatch_create(claw_lua_hw_dispatch_handle_t *out)
{
    *out = NULL;
    return ESP_OK;
}

void claw_lua_hw_dispatch_delete(claw_lua_hw_dispatch_handle_t handle)
{
    (void)handle;
}

const char *esp_err_to_name(esp_err_t err)
{
    (void)err;
    return "host error";
}
