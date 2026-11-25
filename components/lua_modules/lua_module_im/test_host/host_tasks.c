/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Real POSIX tasks for tests that do not link the Lua runtime's platform port.
// Backend tests may override these with their instrumented task implementation.
#include "claw_task.h"
#include <pthread.h>
#include <stdlib.h>

typedef struct {
    TaskFunction_t function;
    void *ctx;
} task_t;
static void *run_task(void *arg)
{
    task_t task = *(task_t *)arg;
    free(arg);
    task.function(task.ctx);
    return NULL;
}

__attribute__((weak)) BaseType_t claw_task_create(const claw_task_config_t *config, TaskFunction_t function,
                                                  void *ctx, TaskHandle_t *out)
{
    (void)config;
    if (out) {
        *out = NULL;
    }
    task_t *task = malloc(sizeof(*task));
    if (!task) {
        return 0;
    }
    *task = (task_t) {
        .function = function, .ctx = ctx
    };
    pthread_t thread;
    if (pthread_create(&thread, NULL, run_task, task)) {
        free(task);
        return 0;
    }
    pthread_detach(thread);
    return pdPASS;
}

__attribute__((weak)) void claw_task_delete(TaskHandle_t task)
{
    (void)task;
    pthread_exit(NULL);
}
