/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "settings_schema.h"
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "wifi_settings.def"
#undef SETTINGS_FIELD
} wifi_settings_t;
extern const settings_schema_t wifi_settings_schema;
esp_err_t wifi_settings_validate(const void *config, const char **message);
