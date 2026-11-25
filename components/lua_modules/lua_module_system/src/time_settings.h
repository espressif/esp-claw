/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "settings_schema.h"
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "time_settings.def"
#undef SETTINGS_FIELD
} time_settings_t;
extern const settings_schema_t time_settings_schema;
esp_err_t time_settings_validate(const void *config, const char **message);
