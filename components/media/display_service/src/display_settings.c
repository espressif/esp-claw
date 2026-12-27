/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "display_settings.h"

#define SETTINGS_CONFIG_TYPE display_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "display_settings.def"
};
#undef SETTINGS_FIELD
#undef SETTINGS_CONFIG_TYPE

const settings_schema_t display_settings_schema = SETTINGS_SCHEMA("display", "cfg_display", display_settings_t, fields, NULL);
