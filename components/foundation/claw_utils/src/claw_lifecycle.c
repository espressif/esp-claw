/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_lifecycle.h"
#include <stdlib.h>
#include <stdatomic.h>
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#define SHUTDOWN_POLL_MS 5
#define SHUTDOWN_STACK_BYTES 8192
typedef enum {
    LIFECYCLE_NEW = 0,
    LIFECYCLE_STARTING,
    LIFECYCLE_READY,
    LIFECYCLE_STOPPING,
    LIFECYCLE_DRAINED,
} lifecycle_phase_t;

struct claw_lifecycle_t {
    SemaphoreHandle_t lock;
    claw_lifecycle_config_t config;
    lifecycle_phase_t phase;
    size_t leases;
    atomic_bool worker_running;
    esp_err_t result;
    int64_t deadline;
};
static _Thread_local claw_lifecycle_handle_t current_worker;
uint32_t claw_lifecycle_remaining_ms(int64_t deadline)
{
    int64_t remaining = deadline - esp_timer_get_time();
    if (remaining <= 0) {
        return 0;
    }
    uint64_t ms = (remaining + 999) / 1000;
    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

static void poll_pause(uint32_t remaining)
{
    uint32_t wait = remaining < SHUTDOWN_POLL_MS ? remaining : SHUTDOWN_POLL_MS;
    TickType_t ticks = pdMS_TO_TICKS(wait);
    vTaskDelay(ticks ? ticks : 1);
}

esp_err_t claw_lifecycle_create(const claw_lifecycle_config_t *config, claw_lifecycle_handle_t *out)
{
    if (!config || !config->drain || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = calloc(1, sizeof(**out));
    if (!*out) {
        return ESP_ERR_NO_MEM;
    }
    (*out)->config = *config;
    (*out)->lock = xSemaphoreCreateMutex();
    if (!(*out)->lock) {
        free(*out);
        *out = NULL;
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&(*out)->worker_running, false);
    return ESP_OK;
}

esp_err_t claw_lifecycle_start_acquire(claw_lifecycle_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    esp_err_t err = (h->phase == LIFECYCLE_NEW && h->leases < SIZE_MAX) ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        h->phase = LIFECYCLE_STARTING;
        ++h->leases;
    }
    xSemaphoreGive(h->lock);
    return err;
}

esp_err_t claw_lifecycle_open(claw_lifecycle_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    esp_err_t err = (h->phase == LIFECYCLE_NEW || h->phase == LIFECYCLE_STARTING) ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        h->phase = LIFECYCLE_READY;
    }
    xSemaphoreGive(h->lock);
    return err;
}

bool claw_lifecycle_acquire(claw_lifecycle_handle_t h)
{
    if (!h) {
        return false;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    bool allowed = h->phase == LIFECYCLE_READY && h->leases < SIZE_MAX;
    if (allowed) {
        ++h->leases;
    }
    xSemaphoreGive(h->lock);
    return allowed;
}

void claw_lifecycle_release(claw_lifecycle_handle_t h)
{
    if (!h) {
        return;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    if (h->leases) {
        --h->leases;
    }
    xSemaphoreGive(h->lock);
}

static void cleanup_worker(void *ctx)
{
    claw_lifecycle_handle_t h = ctx;
    current_worker = h;
    esp_err_t result = ESP_ERR_TIMEOUT;
    for (;;) {
        xSemaphoreTake(h->lock, portMAX_DELAY);
        bool busy = h->leases != 0;
        int64_t deadline = h->deadline;
        xSemaphoreGive(h->lock);
        if (!busy) {
            result = h->config.drain(h->config.ctx, deadline);
            if (result != ESP_ERR_TIMEOUT) {
                break;
            }
            // Retry in the same worker if a concurrent stop() extended the deadline during drain().
            xSemaphoreTake(h->lock, portMAX_DELAY);
            int64_t next_deadline = h->deadline;
            xSemaphoreGive(h->lock);
            if (next_deadline <= deadline || !claw_lifecycle_remaining_ms(next_deadline)) {
                break;
            }
            continue;
        }
        uint32_t remaining = claw_lifecycle_remaining_ms(deadline);
        if (!remaining) {
            break;
        }
        poll_pause(remaining);
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    h->result = result;
    if (result == ESP_OK) {
        h->phase = LIFECYCLE_DRAINED;
    }
    xSemaphoreGive(h->lock);
    current_worker = NULL;
    // No owner access after this release store; kernel retires the task itself.
    atomic_store(&h->worker_running, false);
    claw_task_delete(NULL);
}

esp_err_t claw_lifecycle_stop(claw_lifecycle_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_OK;
    }
    if (current_worker == h) {
        return ESP_ERR_INVALID_STATE;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        xSemaphoreTake(h->lock, portMAX_DELAY);
        if (h->phase == LIFECYCLE_DRAINED) {
            xSemaphoreGive(h->lock);
            return ESP_OK;
        }
        h->phase = LIFECYCLE_STOPPING;
        if (!atomic_load(&h->worker_running)) {
            h->deadline = deadline;
            atomic_store(&h->worker_running, true);
            static const claw_task_config_t task = {.name = "claw_shutdown",
                                                    .stack_size = SHUTDOWN_STACK_BYTES,
                                                    .priority = 5,
                                                    .core_id = tskNO_AFFINITY,
                                                    .stack_policy = CLAW_TASK_STACK_INTERNAL_ONLY
                                                   };
            if (claw_task_create(&task, cleanup_worker, h, NULL) != pdPASS) {
                atomic_store(&h->worker_running, false);
                xSemaphoreGive(h->lock);
                return ESP_ERR_NO_MEM;
            }
        } else if (deadline > h->deadline) {
            h->deadline = deadline;
        }
        xSemaphoreGive(h->lock);

        while (atomic_load(&h->worker_running)) {
            uint32_t remaining = claw_lifecycle_remaining_ms(deadline);
            if (!remaining) {
                return ESP_ERR_TIMEOUT;
            }
            poll_pause(remaining);
        }
        xSemaphoreTake(h->lock, portMAX_DELAY);
        esp_err_t result = h->result;
        xSemaphoreGive(h->lock);
        if (result != ESP_ERR_TIMEOUT || claw_lifecycle_remaining_ms(deadline) == 0) {
            return result;
        }
    }
}

esp_err_t claw_lifecycle_delete(claw_lifecycle_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    bool busy = h->leases || atomic_load(&h->worker_running) ||
                (h->phase != LIFECYCLE_NEW && h->phase != LIFECYCLE_DRAINED);
    xSemaphoreGive(h->lock);
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    vSemaphoreDelete(h->lock);
    free(h);
    return ESP_OK;
}
