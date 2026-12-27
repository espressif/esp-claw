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
 * @brief Persistent display settings structure generated from display_settings.def
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "display_settings.def"
#undef SETTINGS_FIELD
} display_settings_t;

/**
 * @brief Settings schema descriptor for display configuration
 */
extern const settings_schema_t display_settings_schema;

#ifdef __cplusplus
}
#endif
