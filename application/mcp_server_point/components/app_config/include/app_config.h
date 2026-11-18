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

#define APP_CONFIG_STR_LEN 320

typedef struct {
    char wifi_ssid[APP_CONFIG_STR_LEN];
    char wifi_password[APP_CONFIG_STR_LEN];
} app_config_t;

// Reads the stored Wi-Fi credentials; absent keys fall back to the Kconfig defaults.
esp_err_t app_config_load(app_config_t *config);

#ifdef __cplusplus
}
#endif
