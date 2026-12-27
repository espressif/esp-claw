/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "telegram_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE telegram_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "telegram_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t telegram_settings_schema = SETTINGS_SCHEMA("im.telegram", "cfg_telegram", telegram_settings_t, fields, NULL);
