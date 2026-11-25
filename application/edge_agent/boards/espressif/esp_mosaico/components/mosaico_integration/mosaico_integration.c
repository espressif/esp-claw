/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "esp_board_manager_includes.h"
#include "esp_log.h"
#include "iris_ota_support.h"
#include "mosaico_camera_service.h"

static const char *TAG = "mosaico_integration";

/* The Board Manager device handle points here so it stays non-NULL even when the service is unavailable. */
static mosaico_camera_service_handle_t s_camera_service;

/* Overrides the weak hook in main.c; Iris owns the application USB link. */
void edge_agent_board_start(void)
{
    iris_ota_support_start();
}

/* The camera is optional: failures are logged and never fail Board Manager init. */
static int camera_service_init(void *config, int cfg_size, void **device_handle)
{
    (void)config;
    (void)cfg_size;
    esp_err_t err = mosaico_camera_service_create(&s_camera_service);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera service unavailable: %s", esp_err_to_name(err));
    }
    *device_handle = &s_camera_service;
    return ESP_OK;
}

static int camera_service_deinit(void *device_handle)
{
    mosaico_camera_service_handle_t *service = device_handle;
    if (*service == NULL) {
        return ESP_OK;
    }
    esp_err_t err = mosaico_camera_service_delete(*service);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Delete camera service failed: %s", esp_err_to_name(err));
        return err;
    }
    *service = NULL;
    return ESP_OK;
}

CUSTOM_DEVICE_IMPLEMENT(camera_service, camera_service_init, camera_service_deinit);
