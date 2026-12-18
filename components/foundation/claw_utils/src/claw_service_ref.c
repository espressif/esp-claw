/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_service_ref.h"
#include <stdlib.h>
#include <stdbool.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#define SERVICE_REF_POLL_MS 10
struct claw_service_ref_t {
    SemaphoreHandle_t mutex;
    void *service;
    size_t leases;
    bool blocked;
};
esp_err_t claw_service_ref_create(claw_service_ref_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_service_ref_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->mutex = xSemaphoreCreateMutex();
    if (!handle->mutex) {
        free(handle);
        return ESP_ERR_NO_MEM;
    }
    *out = handle;
    return ESP_OK;
}

void *claw_service_ref_acquire(claw_service_ref_handle_t handle)
{
    if (!handle) {
        return NULL;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    void *service = handle->blocked ? NULL : handle->service;
    if (service) {
        ++handle->leases;
    }
    xSemaphoreGive(handle->mutex);
    return service;
}

void claw_service_ref_release(claw_service_ref_handle_t handle)
{
    if (!handle) {
        return;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    if (handle->leases) {
        --handle->leases;
    }
    xSemaphoreGive(handle->mutex);
}

esp_err_t claw_service_ref_quiesce(claw_service_ref_handle_t handle, uint32_t timeout_ms)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    for (;;) {
        xSemaphoreTake(handle->mutex, portMAX_DELAY);
        handle->blocked = true;
        bool drained = !handle->leases;
        xSemaphoreGive(handle->mutex);
        if (drained) {
            return ESP_OK;
        }
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(SERVICE_REF_POLL_MS));
    }
}

esp_err_t claw_service_ref_set(claw_service_ref_handle_t handle, void *service)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
    esp_err_t err = handle->leases && service != handle->service ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        handle->service = service;
        handle->blocked = false;
    }
    xSemaphoreGive(handle->mutex);
    return err;
}

esp_err_t claw_service_ref_delete(claw_service_ref_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (claw_service_ref_quiesce(handle, 0) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    vSemaphoreDelete(handle->mutex);
    free(handle);
    return ESP_OK;
}
