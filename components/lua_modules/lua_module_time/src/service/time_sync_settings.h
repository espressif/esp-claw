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
 * @brief SNTP time synchronization settings structure
 *
 *        Fields are generated from `time_sync_settings.def`.
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "time_sync_settings.def"
#undef SETTINGS_FIELD
} time_sync_settings_t;

/**
 * @brief Settings schema descriptor for SNTP time synchronization configuration
 */
extern const settings_schema_t time_sync_settings_schema;

#ifdef __cplusplus
}
#endif
