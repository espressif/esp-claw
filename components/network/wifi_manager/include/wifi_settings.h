/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Persistent Wi-Fi settings structure generated from wifi_settings.def
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "wifi_settings.def"
#undef SETTINGS_FIELD
} wifi_settings_t;

/**
 * @brief Settings schema descriptor for Wi-Fi configuration
 */
extern const settings_schema_t wifi_settings_schema;

/**
 * @brief Validate a wifi_settings_t instance
 *
 *        Checks that STA and SoftAP passwords are either empty or between 8 and 63 bytes.
 *
 * @param[in]  config   Pointer to a wifi_settings_t structure
 * @param[out] message  Optional static validation error message on failure, or NULL to ignore
 *
 * @return
 *       - ESP_OK               Settings are valid
 *       - ESP_ERR_INVALID_ARG  Password length is invalid
 */
esp_err_t wifi_settings_validate(const void *config, const char **message);

#ifdef __cplusplus
}
#endif
