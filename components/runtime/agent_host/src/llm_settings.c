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

#if CONFIG_LLM_TRIAL_ENABLE
#define TRIAL_PROVIDER "trial"
#define TRIAL_BACKEND "openai_compatible"
#define TRIAL_MODEL "device-chat"

void llm_settings_select_trial(llm_settings_t *settings)
{
    strcpy(settings->llm_endpoint_provider, TRIAL_PROVIDER);
    strcpy(settings->llm_backend_type, TRIAL_BACKEND);
    strcpy(settings->llm_model, TRIAL_MODEL);
    strcpy(settings->llm_max_tokens_field, "max_tokens");
    strcpy(settings->llm_supports_vision, "true");
}
#endif

bool llm_settings_is_trial(const llm_settings_t *settings)
{
#if CONFIG_LLM_TRIAL_ENABLE
    return !strcmp(settings->llm_endpoint_provider, TRIAL_PROVIDER);
#else
    (void)settings;
    return false;
#endif
}

esp_err_t llm_settings_validate(const void *value, const char **message)
{
    const llm_settings_t *config = value;
#if CONFIG_LLM_TRIAL_ENABLE
    if (!config->llm_endpoint_provider[0]) {
        if (message) {
            *message = "LLM endpoint provider is required";
        }
        return ESP_ERR_INVALID_ARG;
    }
    if (llm_settings_is_trial(config)) {
        if (strcmp(config->llm_backend_type, TRIAL_BACKEND) || strcmp(config->llm_model, TRIAL_MODEL) ||
                config->llm_api_key[0] || config->llm_base_url[0] || config->llm_auth_type[0]) {
            if (message) {
                *message = "Trial uses device-chat with device-managed credentials and URL";
            }
            return ESP_ERR_INVALID_ARG;
        }
        return ESP_OK;
    }
#endif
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
