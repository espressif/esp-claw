/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Persisted image generation settings populated from `image_gen_settings.def`
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "image_gen_settings.def"
#undef SETTINGS_FIELD
} image_gen_settings_t;

/**
 * @brief Settings schema descriptor for image_gen_settings_t
 */
extern const settings_schema_t image_gen_settings_schema;

/**
 * @brief Validate an image_gen_settings_t record
 *
 *        An all-empty backend/model/URL/key set is valid and leaves image generation disabled.
 *
 * @param[in]  value    Pointer to an image_gen_settings_t instance
 * @param[out] message  Optional human-readable error message on failure; may be NULL
 *
 * @return
 *       - ESP_OK               When the settings are valid
 *       - ESP_ERR_INVALID_ARG  When required fields are incomplete or the base URL scheme is invalid
 */
esp_err_t image_gen_settings_validate(const void *value, const char **message);

/**
 * @brief Check whether any image generation endpoint or credential field is populated
 *
 * @param[in] settings  Image generation settings record
 *
 * @return True if at least one of backend_type, api_key, model, or base_url is non-empty
 */
bool image_gen_settings_is_configured(const image_gen_settings_t *settings);

#ifdef __cplusplus
}
#endif
