/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_service.h"

#include <stdlib.h>
#include <string.h>

#include "claw_scheduler_internal.h"
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"

#define SCHEDULER_SERVICE_RECONFIGURE_MS 5000

static const char *TAG = "scheduler_service";

struct claw_scheduler_service_t {
    claw_service_ref_handle_t ref;
    claw_scheduler_handle_t scheduler;
    claw_scheduler_config_t config;
    char schedules_path[CLAW_SCHEDULER_PATH_BUF_LEN];
    char recovery_path[CLAW_SCHEDULER_PATH_BUF_LEN];
};

static uint32_t remaining_ms(int64_t start_us, uint32_t timeout_ms)
{
    int64_t elapsed_ms = (esp_timer_get_time() - start_us) / 1000;
    return elapsed_ms < timeout_ms ? timeout_ms - (uint32_t)elapsed_ms : 0;
}

esp_err_t claw_scheduler_service_create(const claw_scheduler_service_config_t *config,
                                        claw_scheduler_service_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && config->schedules_path && config->publish_event && ret_handle, ESP_ERR_INVALID_ARG, TAG,
                        "invalid arguments");
    *ret_handle = NULL;
    claw_scheduler_service_handle_t handle = calloc(1, sizeof(*handle));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory for scheduler service");
    handle->config = *config;
    handle->config.schedules_path = handle->schedules_path;
    handle->config.recovery_schedules_path = config->recovery_schedules_path ? handle->recovery_path : NULL;
    esp_err_t err = ESP_ERR_INVALID_SIZE;
    if (strlcpy(handle->schedules_path, config->schedules_path, CLAW_SCHEDULER_PATH_BUF_LEN) < CLAW_SCHEDULER_PATH_BUF_LEN &&
        (!config->recovery_schedules_path ||
         strlcpy(handle->recovery_path, config->recovery_schedules_path, CLAW_SCHEDULER_PATH_BUF_LEN) < CLAW_SCHEDULER_PATH_BUF_LEN)) {
        err = claw_service_ref_create(&handle->ref);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "create failed: %s", esp_err_to_name(err));
        free(handle);
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}

static esp_err_t scheduler_service_disable(claw_scheduler_service_handle_t handle)
{
    ESP_RETURN_ON_ERROR(claw_service_ref_quiesce(handle->ref, SCHEDULER_SERVICE_RECONFIGURE_MS), TAG,
                        "Drain scheduler borrowers");
    if (handle->scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_stop(handle->scheduler, SCHEDULER_SERVICE_RECONFIGURE_MS), TAG,
                            "Stop scheduler");
        ESP_RETURN_ON_ERROR(claw_scheduler_delete(handle->scheduler), TAG, "Delete scheduler");
        handle->scheduler = NULL;
    }
    return claw_service_ref_set(handle->ref, NULL);
}

static esp_err_t scheduler_service_enable(claw_scheduler_service_handle_t handle)
{
    if (handle->scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_stop(handle->scheduler, SCHEDULER_SERVICE_RECONFIGURE_MS), TAG,
                            "Join scheduler before reopening");
        ESP_RETURN_ON_ERROR(claw_scheduler_start(handle->scheduler), TAG, "Restart scheduler");
        return claw_service_ref_set(handle->ref, handle->scheduler);
    }
    ESP_RETURN_ON_ERROR(claw_scheduler_create(&handle->config, &handle->scheduler), TAG, "Create scheduler");
    esp_err_t err = claw_scheduler_start(handle->scheduler);
    if (err == ESP_OK) {
        err = claw_service_ref_set(handle->ref, handle->scheduler);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start failed: %s", esp_err_to_name(err));
        (void)claw_scheduler_stop(handle->scheduler, SCHEDULER_SERVICE_RECONFIGURE_MS);
        (void)claw_scheduler_delete(handle->scheduler);
        handle->scheduler = NULL;
    }
    return err;
}

esp_err_t claw_scheduler_service_apply_settings(claw_scheduler_service_handle_t handle,
                                                const scheduler_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    return strcmp(settings->scheduler_enabled, "true") == 0 ? scheduler_service_enable(handle)
                                                            : scheduler_service_disable(handle);
}

claw_service_ref_handle_t claw_scheduler_service_get_ref(claw_scheduler_service_handle_t handle)
{
    return handle ? handle->ref : NULL;
}

esp_err_t claw_scheduler_service_handle_time_sync(claw_scheduler_service_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    claw_scheduler_handle_t scheduler = claw_service_ref_acquire(handle->ref);
    if (!scheduler) {
        return ESP_OK;
    }
    esp_err_t err = claw_scheduler_handle_time_sync(scheduler);
    claw_service_ref_release(handle->ref);
    return err;
}

esp_err_t claw_scheduler_service_complete_event(claw_scheduler_service_handle_t handle, const char *event_id,
                                                esp_err_t result)
{
    ESP_RETURN_ON_FALSE(handle && event_id, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    claw_scheduler_handle_t scheduler = claw_service_ref_acquire(handle->ref);
    if (!scheduler) {
        return ESP_OK;
    }
    esp_err_t err = claw_scheduler_complete_event(scheduler, event_id, result);
    claw_service_ref_release(handle->ref);
    return err;
}

esp_err_t claw_scheduler_service_stop(claw_scheduler_service_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    const int64_t start = esp_timer_get_time();
    if (handle->scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_stop(handle->scheduler, timeout_ms), TAG, "Drain scheduler");
    }
    return claw_service_ref_quiesce(handle->ref, remaining_ms(start, timeout_ms));
}

esp_err_t claw_scheduler_service_delete(claw_scheduler_service_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    if (handle->scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_delete(handle->scheduler), TAG, "Delete scheduler");
        handle->scheduler = NULL;
    }
    ESP_RETURN_ON_ERROR(claw_service_ref_delete(handle->ref), TAG, "Delete scheduler reference");
    free(handle);
    return ESP_OK;
}
