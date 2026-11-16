// SPDX-License-Identifier: Apache-2.0
#include "app_lua_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE app_lua_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "app_lua_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t app_lua_settings_schema = SETTINGS_SCHEMA("lua_modules", "cfg_lua", app_lua_settings_t, fields, NULL);
