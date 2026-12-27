/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include "audio_core.h"

#define AUDIO_SERVICE_MAX_INSTANCES 4

struct audio_service {
    SemaphoreHandle_t lock;
    size_t limit;
    size_t used;
};

esp_err_t audio_service_create(const audio_service_config_t *config, audio_service_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!config || !config->max_instances || config->max_instances > AUDIO_SERVICE_MAX_INSTANCES) {
        return ESP_ERR_INVALID_ARG;
    }
    audio_service_handle_t service = calloc(1, sizeof(*service));
    if (!service) {
        return ESP_ERR_NO_MEM;
    }
    service->lock = xSemaphoreCreateMutex();
    if (!service->lock) {
        free(service);
        service = NULL;
        return ESP_ERR_NO_MEM;
    }
    service->limit = config->max_instances;
    *out = service;
    return ESP_OK;
}

esp_err_t audio_service_delete(audio_service_handle_t service)
{
    if (!service) {
        return ESP_OK;
    }
    xSemaphoreTake(service->lock, portMAX_DELAY);
    bool busy = service->used != 0;
    xSemaphoreGive(service->lock);
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    vSemaphoreDelete(service->lock);
    service->lock = NULL;
    free(service);
    service = NULL;
    return ESP_OK;
}

esp_err_t audio_service_get_usage(audio_service_handle_t service, size_t *total, size_t *used)
{
    if (!service || !total || !used) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(service->lock, portMAX_DELAY);
    *total = service->limit;
    *used = service->used;
    xSemaphoreGive(service->lock);
    return ESP_OK;
}

esp_err_t audio_service_acquire(audio_service_handle_t service)
{
    if (!service) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(service->lock, portMAX_DELAY);
    esp_err_t err = service->used < service->limit ? ESP_OK : CLAW_LUA_ERR_BUSY;
    if (err == ESP_OK) {
        service->used++;
    }
    xSemaphoreGive(service->lock);
    return err;
}

void audio_service_release(audio_service_handle_t service)
{
    if (!service) {
        return;
    }
    xSemaphoreTake(service->lock, portMAX_DELAY);
    assert(service->used > 0);
    service->used--;
    xSemaphoreGive(service->lock);
}
