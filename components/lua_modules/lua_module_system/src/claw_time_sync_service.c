/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_time_sync_service.h"

#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"

#define TIME_SYNC_SERVICE_RECONFIGURE_MS 5000

static const char *TAG = "time_sync_service";

struct claw_time_sync_service_t {
    claw_service_ref_handle_t ref;
    claw_time_sync_handle_t time_sync;
    claw_time_sync_config_t config; // Borrowed by claw_time_sync until its delete.
};

static uint32_t remaining_ms(int64_t start_us, uint32_t timeout_ms)
{
    int64_t elapsed_ms = (esp_timer_get_time() - start_us) / 1000;
    return elapsed_ms < timeout_ms ? timeout_ms - (uint32_t)elapsed_ms : 0;
}

esp_err_t claw_time_sync_service_create(const claw_time_sync_config_t *config,
                                        claw_time_sync_service_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && ret_handle, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    *ret_handle = NULL;
    claw_time_sync_service_handle_t handle = calloc(1, sizeof(*handle));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory for time sync service");
    handle->config = *config;
    esp_err_t err = claw_service_ref_create(&handle->ref);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "create reference failed: %s", esp_err_to_name(err));
        free(handle);
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}

static esp_err_t time_sync_service_disable(claw_time_sync_service_handle_t handle)
{
    ESP_RETURN_ON_ERROR(claw_service_ref_quiesce(handle->ref, TIME_SYNC_SERVICE_RECONFIGURE_MS), TAG,
                        "Drain time sync borrowers");
    if (handle->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_stop(handle->time_sync, TIME_SYNC_SERVICE_RECONFIGURE_MS), TAG,
                            "Stop time sync");
        ESP_RETURN_ON_ERROR(claw_time_sync_delete(handle->time_sync), TAG, "Delete time sync");
        handle->time_sync = NULL;
    }
    return claw_service_ref_set(handle->ref, NULL);
}

static esp_err_t time_sync_service_enable(claw_time_sync_service_handle_t handle)
{
    if (handle->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_stop(handle->time_sync, TIME_SYNC_SERVICE_RECONFIGURE_MS), TAG,
                            "Join time sync before reopening");
        ESP_RETURN_ON_ERROR(claw_time_sync_start(handle->time_sync), TAG, "Restart time sync");
        return claw_service_ref_set(handle->ref, handle->time_sync);
    }
    ESP_RETURN_ON_ERROR(claw_time_sync_create(&handle->config, &handle->time_sync), TAG, "Create time sync");
    esp_err_t err = claw_time_sync_start(handle->time_sync);
    if (err == ESP_OK) {
        err = claw_service_ref_set(handle->ref, handle->time_sync);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
        (void)claw_time_sync_stop(handle->time_sync, TIME_SYNC_SERVICE_RECONFIGURE_MS);
        (void)claw_time_sync_delete(handle->time_sync);
        handle->time_sync = NULL;
    }
    return err;
}

esp_err_t claw_time_sync_service_apply_settings(claw_time_sync_service_handle_t handle,
                                                const time_sync_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    return strcmp(settings->time_sync_enabled, "true") == 0 ? time_sync_service_enable(handle)
                                                            : time_sync_service_disable(handle);
}

claw_service_ref_handle_t claw_time_sync_service_get_ref(claw_time_sync_service_handle_t handle)
{
    return handle ? handle->ref : NULL;
}

esp_err_t claw_time_sync_service_stop(claw_time_sync_service_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    const int64_t start = esp_timer_get_time();
    if (handle->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_stop(handle->time_sync, timeout_ms), TAG, "Drain time sync");
    }
    return claw_service_ref_quiesce(handle->ref, remaining_ms(start, timeout_ms));
}

esp_err_t claw_time_sync_service_delete(claw_time_sync_service_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    if (handle->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_delete(handle->time_sync), TAG, "Delete time sync");
        handle->time_sync = NULL;
    }
    ESP_RETURN_ON_ERROR(claw_service_ref_delete(handle->ref), TAG, "Delete time sync reference");
    free(handle);
    return ESP_OK;
}
