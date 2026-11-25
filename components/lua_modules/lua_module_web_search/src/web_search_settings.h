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
 * @brief Persisted web search settings populated from `web_search_settings.def`
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "web_search_settings.def"
#undef SETTINGS_FIELD
} web_search_settings_t;

/**
 * @brief Settings schema descriptor for web_search_settings_t
 */
extern const settings_schema_t web_search_settings_schema;

#ifdef __cplusplus
}
#endif
