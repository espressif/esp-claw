#pragma once
#include "app_claw.h"
// Strict typed service settings; no name-to-operation dispatcher.
esp_err_t app_service_config_validate(const app_claw_config_t *config);
bool app_channel_enabled(const char *selection, const char *channel);

// Compare only LLM fields that affect the root Agent or image inspection.
bool app_llm_config_changed(const app_claw_config_t *previous, const app_claw_config_t *next);
