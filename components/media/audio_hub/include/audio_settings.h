/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Persistent audio hub settings generated from audio_settings.def
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "audio_settings.def"
#undef SETTINGS_FIELD
} audio_settings_t;

/**
 * @brief Settings schema descriptor for audio configuration
 */
extern const settings_schema_t audio_settings_schema;

/**
 * @brief Apply persisted audio settings to the running mixer and capture hubs
 *
 * @param[in] settings  Audio settings to apply
 *
 * @return
 *       - ESP_OK                 Applied live
 *       - ESP_ERR_INVALID_ARG    settings is NULL or a field cannot be parsed
 *       - ESP_ERR_NOT_SUPPORTED  Audio hub is not started
 *       - Others                 Error from codec controls
 */
esp_err_t audio_hub_apply_settings(const audio_settings_t *settings);

#ifdef __cplusplus
}
#endif
