/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_task.h"
#include "esp_err.h"
#include <pthread.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <time.h>
typedef struct {
    TaskFunction_t function;
    void *arg;
} task_t;
static atomic_bool fail_next;
static atomic_int active_tasks;
unsigned host_active_tasks(void)
{
    return (unsigned)atomic_load(&active_tasks);
}

void host_fail_next_task(void)
{
    atomic_store(&fail_next, true);
}

static void *run(void *arg)
{
    task_t task = *(task_t *)arg;
    free(arg);
    task.function(task.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *config, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    (void)config; (void)out;
    if (atomic_exchange(&fail_next, false)) {
        return 0;
    }
    task_t *task = malloc(sizeof(*task)); if (!task) {
        return 0;
    }
    *task = (task_t) {
        fn, arg
    };
    pthread_t thread;
    atomic_fetch_add(&active_tasks, 1);
    if (pthread_create(&thread, NULL, run, task)) {
        atomic_fetch_sub(&active_tasks, 1);
        free(task);
        return 0;
    }
    pthread_detach(thread); return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    (void)task;
    atomic_fetch_sub(&active_tasks, 1);
    pthread_exit(NULL);
}

int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000LL + now.tv_nsec / 1000;
}

const char *esp_err_to_name(esp_err_t err)
{
    return err == ESP_OK ? "ESP_OK" : "injected failure";
}
