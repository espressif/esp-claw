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
 * @brief Persisted HTTP policy settings populated from `http_settings.def`
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "http_settings.def"
#undef SETTINGS_FIELD
} http_settings_t;

/**
 * @brief Settings schema descriptor for http_settings_t
 */
extern const settings_schema_t http_settings_schema;

#ifdef __cplusplus
}
#endif
