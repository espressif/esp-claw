/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "llm_settings.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE llm_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "llm_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t llm_settings_schema = SETTINGS_SCHEMA("llm", "cfg_llm", llm_settings_t, fields, llm_settings_validate);

esp_err_t llm_settings_validate(const void *value, const char **message)
{
    const llm_settings_t *config = value;
    bool configured = llm_settings_is_configured(config);
    if (configured && (!config->llm_backend_type[0] || !config->llm_model[0] || !config->llm_base_url[0] ||
                       (strcmp(config->llm_auth_type, "none") && !config->llm_api_key[0]))) {
        if (message) {
            *message = "LLM backend, model, URL and credentials must form a complete configuration";
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (config->llm_base_url[0] && strncmp(config->llm_base_url, "http://", 7) && strncmp(config->llm_base_url, "https://", 8)) {
        if (message) {
            *message = "LLM URL must use HTTP or HTTPS";
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

bool llm_settings_is_configured(const llm_settings_t *settings)
{
    return settings->llm_backend_type[0] || settings->llm_api_key[0] || settings->llm_model[0] || settings->llm_base_url[0];
}

void llm_settings_to_api_config(const llm_settings_t *settings, claw_agent_api_config_t *api)
{
    *api = (claw_agent_api_config_t) {
        .api_key = settings->llm_api_key,
        .backend_type = settings->llm_backend_type,
        .model = settings->llm_model,
        .base_url = settings->llm_base_url,
        .auth_type = settings->llm_auth_type,
        .max_tokens_field = settings->llm_max_tokens_field,
        .reasoning_effort = settings->llm_reasoning_effort,
        .timeout_ms = strtoul(settings->llm_timeout_ms, NULL, 10),
        .max_tokens = strtoul(settings->llm_max_tokens, NULL, 10),
        .image_max_bytes = strtoul(settings->llm_default_image_max_bytes, NULL, 10),
        .image_remote_url_only = strcmp(settings->llm_image_remote_url_only, "true") == 0,
        .trace_header = strcmp(settings->llm_trace_header, "true") == 0,
    };
}
