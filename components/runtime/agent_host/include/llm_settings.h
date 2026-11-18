/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "claw_agent.h"
#include "settings_schema.h"
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "llm_settings.def"
#undef SETTINGS_FIELD
} llm_settings_t;
extern const settings_schema_t llm_settings_schema;
esp_err_t llm_settings_validate(const void *config, const char **message);
bool llm_settings_is_configured(const llm_settings_t *settings);
// The API config borrows strings from settings; numeric fields must already pass schema validation.
void llm_settings_to_api_config(const llm_settings_t *settings, claw_agent_api_config_t *api);
