/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum string field buffer length in bytes, including NUL terminator
 */
#define APP_CONFIG_STR_LEN 320

/**
 * @brief Application Wi-Fi credentials loaded from NVS
 */
typedef struct {
    char wifi_ssid[APP_CONFIG_STR_LEN];     /*!< Wi-Fi STA SSID */
    char wifi_password[APP_CONFIG_STR_LEN]; /*!< Wi-Fi STA password */
} app_config_t;

/**
 * @brief Read stored Wi-Fi credentials from NVS
 *
 *        Absent keys fall back to the Kconfig defaults.
 *
 * @param[out] config  Destination struct for loaded credentials
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config is NULL
 *       - Others               Error from settings store
 */
esp_err_t app_config_load(app_config_t *config);

#ifdef __cplusplus
}
#endif
