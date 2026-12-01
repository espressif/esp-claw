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
 * @brief System timezone settings structure
 *
 *        Fields are generated from `time_settings.def`.
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "time_settings.def"
#undef SETTINGS_FIELD
} time_settings_t;

/**
 * @brief Settings schema descriptor for system timezone configuration
 */
extern const settings_schema_t time_settings_schema;

/**
 * @brief Validate a time_settings_t configuration struct
 *
 *        Requires a non-empty POSIX TZ string containing no newline characters.
 *
 * @param[in]  config   Pointer to a time_settings_t instance
 * @param[out] message  Optional pointer receiving a static validation error string on failure; may be NULL
 *
 * @return
 *       - ESP_OK               Valid configuration
 *       - ESP_ERR_INVALID_ARG  Timezone string is empty or contains a newline
 */
esp_err_t time_settings_validate(const void *config, const char **message);

#ifdef __cplusplus
}
#endif
