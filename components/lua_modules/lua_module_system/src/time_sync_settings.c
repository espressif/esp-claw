/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "time_sync_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE time_sync_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "time_sync_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t time_sync_settings_schema = SETTINGS_SCHEMA("time_sync", "cfg_time_sync", time_sync_settings_t, fields, NULL);
