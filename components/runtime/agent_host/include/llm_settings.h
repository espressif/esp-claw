/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_agent.h"
#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Persisted LLM configuration fields generated from llm_settings.def
 */
typedef struct {
#define SETTINGS_FIELD SETTINGS_DECLARE_FIELD
#include "llm_settings.def"
#undef SETTINGS_FIELD
} llm_settings_t;

/**
 * @brief Settings schema descriptor for llm_settings_t
 */
extern const settings_schema_t llm_settings_schema;

/**
 * @brief Validate cross-field consistency of an llm_settings_t configuration
 *
 * @param[in]  config   Pointer to an llm_settings_t struct
 * @param[out] message  Optional static validation error description; may be NULL
 *
 * @return
 *       - ESP_OK               Configuration is empty or complete and valid
 *       - ESP_ERR_INVALID_ARG  Partially configured, missing required credentials, or URL scheme is not HTTP/HTTPS
 */
esp_err_t llm_settings_validate(const void *config, const char **message);

/**
 * @brief Check whether any primary LLM endpoint field is populated
 *
 * @param[in] settings  Non-NULL LLM settings struct
 *
 * @return
 *       - true   At least one of backend_type, api_key, model, or base_url is non-empty
 *       - false  All primary endpoint fields are empty
 */
bool llm_settings_is_configured(const llm_settings_t *settings);

/**
 * @brief Convert validated LLM settings into a claw_agent_api_config_t
 *
 * @note The output API config borrows string pointers from settings; keep settings alive while api
 *       is used. Numeric string fields in settings must already have passed schema validation.
 *
 * @param[in]  settings  Non-NULL validated LLM settings
 * @param[out] api       Populated API configuration
 */
void llm_settings_to_api_config(const llm_settings_t *settings, claw_agent_api_config_t *api);

#ifdef __cplusplus
}
#endif
