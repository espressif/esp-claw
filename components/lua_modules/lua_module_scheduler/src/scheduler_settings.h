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
 * @brief Scheduler component settings structure generated from scheduler_settings.def
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "scheduler_settings.def"
#undef SETTINGS_FIELD
} scheduler_settings_t;

/**
 * @brief Settings schema descriptor for the scheduler component
 */
extern const settings_schema_t scheduler_settings_schema;

#ifdef __cplusplus
}
#endif
