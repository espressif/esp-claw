/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "web_search_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE web_search_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "web_search_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t web_search_settings_schema = SETTINGS_SCHEMA("web_search", "cfg_search", web_search_settings_t, fields, NULL);
