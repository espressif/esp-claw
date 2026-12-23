/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "settings_schema.h"
#include "system_ui_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Persistent System UI settings
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "system_ui_settings.def"
#undef SETTINGS_FIELD
} system_ui_settings_t;

/**
 * @brief Settings schema for the System UI
 */
extern const settings_schema_t system_ui_settings_schema;

#ifdef __cplusplus
}
#endif
