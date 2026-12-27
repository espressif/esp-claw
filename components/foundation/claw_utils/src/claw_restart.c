/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_restart.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#include "claw_task.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define RESTART_REASON_LEN     32
// Runs the host's full graceful shutdown before restarting.
#define RESTART_TASK_STACK     4096
#define RESTART_TASK_PRIORITY  5
// Bounds each wait so long delays never overflow the tick conversion.
#define RESTART_MAX_WAIT_MS    60000

static const char *TAG = "claw_restart";

struct claw_restart_t {
    claw_restart_config_t config;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t wake;   // Signals the worker that the schedule changed.
    SemaphoreHandle_t exited; // Given by the worker when it stops.
    // Guarded by lock.
    bool worker;
    bool stopping;
    bool pending;
    bool cancellable;
    bool shutting_down;
    int64_t deadline_us;
    char reason[RESTART_REASON_LEN];
};

static void restart_worker(void *arg)
{
    claw_restart_handle_t handle = arg;
    char reason[RESTART_REASON_LEN];
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    while (!handle->stopping) {
        TickType_t wait = portMAX_DELAY;
        if (handle->pending) {
            int64_t remaining_us = handle->deadline_us - esp_timer_get_time();
            if (remaining_us <= 0) {
                handle->pending = false;
                handle->shutting_down = true;
                snprintf(reason, sizeof(reason), "%s", handle->reason);
                break;
            }
            int64_t remaining_ms = (remaining_us + 999) / 1000;
            wait = pdMS_TO_TICKS(remaining_ms < RESTART_MAX_WAIT_MS ? remaining_ms : RESTART_MAX_WAIT_MS);
            wait = wait ? wait : 1;
        }
        xSemaphoreGive(handle->lock);
        xSemaphoreTake(handle->wake, wait);
        xSemaphoreTake(handle->lock, portMAX_DELAY);
    }
    bool restart = handle->shutting_down;
    xSemaphoreGive(handle->lock);
    if (!restart) {
        xSemaphoreGive(handle->exited);
        claw_task_delete(NULL);
        return;
    }
    ESP_LOGW(TAG, "Restarting device: %s", reason);
    if (handle->config.prepare) {
        esp_err_t err = handle->config.prepare(handle->config.ctx);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Graceful shutdown incomplete: %s", esp_err_to_name(err));
        }
    }
    fflush(stdout);
    fflush(stderr);
    esp_restart();
}

static void restart_free(claw_restart_handle_t handle)
{
    if (handle->lock) {
        vSemaphoreDelete(handle->lock);
    }
    if (handle->wake) {
        vSemaphoreDelete(handle->wake);
    }
    if (handle->exited) {
        vSemaphoreDelete(handle->exited);
    }
    free(handle);
}

esp_err_t claw_restart_create(const claw_restart_config_t *config, claw_restart_handle_t *ret_handle)
{
    if (!config || !ret_handle) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_restart_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    handle->lock = xSemaphoreCreateMutex();
    handle->wake = xSemaphoreCreateCounting(1, 0);
    handle->exited = xSemaphoreCreateCounting(1, 0);
    if (!handle->lock || !handle->wake || !handle->exited) {
        restart_free(handle);
        return ESP_ERR_NO_MEM;
    }
    *ret_handle = handle;
    return ESP_OK;
}

esp_err_t claw_restart_delete(claw_restart_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    bool busy = handle->pending || handle->shutting_down;
    bool worker = handle->worker;
    handle->stopping = !busy;
    xSemaphoreGive(handle->lock);
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (worker) {
        xSemaphoreGive(handle->wake);
        xSemaphoreTake(handle->exited, portMAX_DELAY);
    }
    restart_free(handle);
    return ESP_OK;
}

static esp_err_t restart_schedule(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason, bool replace,
                                  claw_restart_commit_fn_t commit, void *ctx)
{
    if (!handle || !reason) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    if (handle->stopping || handle->shutting_down || (handle->pending && !(replace && handle->cancellable))) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!handle->worker) {
        // The worker blocks on the lock until this call returns, so a committed change always has a restart.
        const claw_task_config_t task = {.name = "claw_restart", .stack_size = RESTART_TASK_STACK, .priority = RESTART_TASK_PRIORITY,
                                         .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY
                                        };
        handle->worker = claw_task_create(&task, restart_worker, handle, NULL) == pdPASS;
        err = handle->worker ? ESP_OK : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        handle->pending = true;
        handle->cancellable = !commit;
        handle->deadline_us = esp_timer_get_time() + (int64_t)delay_ms * 1000;
        snprintf(handle->reason, sizeof(handle->reason), "%s", reason);
        if (commit) {
            err = commit(ctx);
            handle->pending = err == ESP_OK;
        }
        xSemaphoreGive(handle->wake);
    }
    xSemaphoreGive(handle->lock);
    return err;
}

esp_err_t claw_restart_request(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason)
{
    return restart_schedule(handle, delay_ms, reason, false, NULL, NULL);
}

esp_err_t claw_restart_replace(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason)
{
    return restart_schedule(handle, delay_ms, reason, true, NULL, NULL);
}

esp_err_t claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                         claw_restart_commit_fn_t commit, void *ctx)
{
    if (!commit) {
        return ESP_ERR_INVALID_ARG;
    }
    return restart_schedule(handle, delay_ms, reason, false, commit, ctx);
}

esp_err_t claw_restart_cancel(claw_restart_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    xSemaphoreTake(handle->lock, portMAX_DELAY);
    if (handle->shutting_down) {
        err = ESP_ERR_INVALID_STATE;
    } else if (!handle->pending) {
        err = ESP_ERR_NOT_FOUND;
    } else if (!handle->cancellable) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        handle->pending = false;
        xSemaphoreGive(handle->wake);
    }
    xSemaphoreGive(handle->lock);
    return err;
}
