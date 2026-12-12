/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "skills_lab_settings.h"
#include <stdint.h>
#define SETTINGS_CONFIG_TYPE skills_lab_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "skills_lab_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t skills_lab_settings_schema = SETTINGS_SCHEMA("skills_lab", "cfg_skills_lab", skills_lab_settings_t,
                                                                     fields, NULL);
