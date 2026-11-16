// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "settings_schema.h"
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "app_llm_settings.def"
#undef SETTINGS_FIELD
} app_llm_settings_t;
extern const settings_schema_t app_llm_settings_schema;
esp_err_t app_llm_settings_validate(const void *config, const char **message);
