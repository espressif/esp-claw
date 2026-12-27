/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "sdkconfig.h"
#include "http_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE http_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "http_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t http_settings_schema = SETTINGS_SCHEMA("http_policy", "cfg_http", http_settings_t, fields, NULL);
