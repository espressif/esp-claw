/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "scheduler_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE scheduler_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "scheduler_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t scheduler_settings_schema = SETTINGS_SCHEMA("scheduler", "cfg_scheduler", scheduler_settings_t, fields, NULL);
