// SPDX-License-Identifier: Apache-2.0
#include "app_llm_settings.h"
#include <limits.h>
#include <string.h>
#define SETTINGS_CONFIG_TYPE app_llm_settings_t
#define SETTINGS_FIELD SETTINGS_DEFINE_FIELD
static const settings_field_t fields[] = {
#include "app_llm_settings.def"
};
#undef SETTINGS_FIELD
const settings_schema_t app_llm_settings_schema = SETTINGS_SCHEMA("llm", "cfg_llm", app_llm_settings_t, fields, app_llm_settings_validate);

esp_err_t app_llm_settings_validate(const void *value, const char **message)
{
    const app_llm_settings_t *config = value;
    bool configured = config->llm_backend_type[0] || config->llm_api_key[0] || config->llm_model[0] || config->llm_base_url[0];
    if (configured && (!config->llm_backend_type[0] || !config->llm_model[0] || !config->llm_base_url[0] ||
        (strcmp(config->llm_auth_type, "none") && !config->llm_api_key[0]))) {
        if (message) *message = "LLM backend, model, URL and credentials must form a complete configuration";
        return ESP_ERR_INVALID_ARG;
    }
    if (config->llm_base_url[0] && strncmp(config->llm_base_url, "http://", 7) && strncmp(config->llm_base_url, "https://", 8)) {
        if (message) *message = "LLM URL must use HTTP or HTTPS";
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}
