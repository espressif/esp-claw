/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_restart.h"
#include "claw_task.h"
#include "esp_timer.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static atomic_bool fail_task;
static atomic_uint restarts, prepares, commits;
// Fired schedulers stay shutting down forever, as on a device; keep them reachable for the leak checker.
static claw_restart_handle_t fired[2];

typedef struct {
    TaskFunction_t fn;
    void *arg;
} invocation_t;
static void *run_worker(void *data)
{
    invocation_t call = *(invocation_t *)data;
    free(data);
    call.fn(call.arg);
    return NULL;
}

BaseType_t claw_task_create(const claw_task_config_t *cfg, TaskFunction_t fn, void *arg, TaskHandle_t *out)
{
    (void)cfg;
    (void)out;
    if (atomic_exchange(&fail_task, false)) {
        return 0;
    }
    invocation_t *call = malloc(sizeof(*call));
    assert(call);
    *call = (invocation_t) {
        fn, arg
    };
    pthread_t thread;
    assert(pthread_create(&thread, NULL, run_worker, call) == 0);
    assert(pthread_detach(thread) == 0);
    return pdPASS;
}

void claw_task_delete(TaskHandle_t task)
{
    assert(!task);
    pthread_exit(NULL);
}

int64_t esp_timer_get_time(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

void esp_restart(void)
{
    atomic_fetch_add(&restarts, 1);
    pthread_exit(NULL);
}

static esp_err_t prepare(void *ctx)
{
    assert(ctx == &prepares);
    atomic_fetch_add(&prepares, 1);
    return ESP_OK;
}

static esp_err_t commit(void *ctx)
{
    atomic_fetch_add(&commits, 1);
    return *(esp_err_t *)ctx;
}

static void wait_restarts(unsigned expected)
{
    for (int i = 0; i < 2000 && atomic_load(&restarts) < expected; ++i) {
        usleep(1000);
    }
    assert(atomic_load(&restarts) == expected && atomic_load(&prepares) == expected);
}

int main(void)
{
    const claw_restart_config_t config = {.prepare = prepare, .ctx = &prepares};
    claw_restart_handle_t restart;
    assert(claw_restart_create(NULL, &restart) == ESP_ERR_INVALID_ARG);

    // Cancellation, worker creation failure and teardown never restart.
    assert(claw_restart_create(&config, &restart) == ESP_OK);
    assert(claw_restart_cancel(restart) == ESP_ERR_NOT_FOUND);
    atomic_store(&fail_task, true);
    assert(claw_restart_request(restart, 10, "no worker") == ESP_ERR_NO_MEM);
    assert(claw_restart_cancel(restart) == ESP_ERR_NOT_FOUND);
    assert(claw_restart_request(restart, 20, "cancelled") == ESP_OK);
    assert(claw_restart_request(restart, 20, "second") == ESP_ERR_INVALID_STATE);
    assert(claw_restart_delete(restart) == ESP_ERR_INVALID_STATE);
    assert(claw_restart_cancel(restart) == ESP_OK);
    usleep(60000);
    assert(atomic_load(&restarts) == 0);
    esp_err_t result = ESP_FAIL;
    assert(claw_restart_request_committed(restart, 10, "commit fails", commit, &result) == ESP_FAIL);
    assert(atomic_load(&commits) == 1 && claw_restart_cancel(restart) == ESP_ERR_NOT_FOUND);
    usleep(40000);
    assert(atomic_load(&restarts) == 0);
    assert(claw_restart_delete(restart) == ESP_OK);

    // A committed restart cannot be cancelled or replaced and drains through prepare once.
    assert(claw_restart_create(&config, &fired[0]) == ESP_OK);
    result = ESP_OK;
    assert(claw_restart_request_committed(fired[0], 30, "format", commit, &result) == ESP_OK);
    assert(claw_restart_cancel(fired[0]) == ESP_ERR_INVALID_STATE);
    assert(claw_restart_replace(fired[0], 0, "settings") == ESP_ERR_INVALID_STATE);
    assert(claw_restart_request(fired[0], 0, "lua") == ESP_ERR_INVALID_STATE);
    wait_restarts(1);
    assert(claw_restart_cancel(fired[0]) == ESP_ERR_INVALID_STATE);
    assert(claw_restart_delete(fired[0]) == ESP_ERR_INVALID_STATE);

    // Replacing shortens a long cancellable delay.
    assert(claw_restart_create(&config, &fired[1]) == ESP_OK);
    assert(claw_restart_request(fired[1], 24 * 60 * 60 * 1000, "lua") == ESP_OK);
    assert(claw_restart_replace(fired[1], 20, "settings") == ESP_OK);
    wait_restarts(2);
    printf("Restart scheduler cancel, replace, commit, task failure and teardown passed\n");
    return 0;
}
