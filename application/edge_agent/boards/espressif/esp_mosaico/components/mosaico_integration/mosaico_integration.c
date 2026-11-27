/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "bsp/esp_mosaico.h"
#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_log.h"
#include "gen_board_revisions.h"
#include "iris_ota_support.h"
#include "mosaico_camera_service.h"

/* Board Manager peripheral that owns mainboard I2C0. */
#define MAINBOARD_I2C_NAME "i2c_master"

static const char *TAG = "mosaico_integration";

/* The Board Manager device handle points here so it stays non-NULL even when the service is unavailable. */
static mosaico_camera_service_handle_t s_camera_service;

/* Overrides the weak hook in main.c; Iris owns the application USB link. */
void edge_agent_board_start(void)
{
    iris_ota_support_start();
}

/* The generated tables describe v1.1 / v1.2; v1.0 boards apply the v1_0 revision before any driver starts. */
esp_err_t esp_board_runtime_pre_init(void)
{
    bsp_board_variant_t variant = BSP_BOARD_VARIANT_V1_2;
    esp_err_t err = bsp_board_variant_get(&variant);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Hardware version unknown (%s); using the v1.1/v1.2 pin map", esp_err_to_name(err));
        return ESP_OK;
    }
    if (variant != BSP_BOARD_VARIANT_V1_0) {
        return ESP_OK;
    }
    err = gen_board_revision_apply_v1_0();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Apply v1.0 board revision failed: %s", esp_err_to_name(err));
    }
    return err;
}

/* v1.0 expansion slots sit on mainboard I2C0; without this the BSP would create a second I2C0 and detach the live pins. */
static esp_err_t share_mainboard_i2c(void)
{
    i2c_master_bus_handle_t bus = NULL;
    ESP_RETURN_ON_ERROR(esp_board_periph_get_handle(MAINBOARD_I2C_NAME, (void **)&bus), TAG, "get mainboard I2C failed");
    return bsp_i2c_attach(bus);
}

/* The camera is optional: failures are logged and never fail Board Manager init. */
static int camera_service_init(void *config, int cfg_size, void **device_handle)
{
    (void)config;
    (void)cfg_size;
    *device_handle = &s_camera_service;
    esp_err_t err = share_mainboard_i2c();
    if (err == ESP_OK) {
        err = mosaico_camera_service_create(&s_camera_service);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Camera service unavailable: %s", esp_err_to_name(err));
    }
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
