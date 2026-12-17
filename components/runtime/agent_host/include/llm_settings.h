/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_agent.h"
#include "sdkconfig.h"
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

#define CLAW_LLM_TRIAL_DEVICE_NAME "llm_trial"

/**
 * @brief Callbacks supplied by runtime to a device-authenticated LLM provider
 */
typedef struct {
    void *ctx;
    bool (*online)(void *ctx);
    esp_err_t (*publish)(void *ctx, const llm_settings_t *settings, const claw_agent_api_config_t *api);
} claw_llm_trial_callbacks_t;

/**
 * @brief Board-provided device-authenticated LLM provider handle
 *
 * Exposed through esp_board_manager as a custom device named CLAW_LLM_TRIAL_DEVICE_NAME.
 */
typedef struct {
    esp_err_t (*enable)(void *ctx, const claw_llm_trial_callbacks_t *callbacks,
                        const llm_settings_t *settings, bool at_boot);
    void (*pause)(void *ctx);
    esp_err_t (*stop)(void *ctx, uint32_t timeout_ms);
    void *ctx;
} claw_llm_trial_provider_t;

/**
 * @brief Check whether device authentication supplies the endpoint and credentials
 *
 * @param[in] settings  Non-NULL LLM settings
 *
 * @return True for the built-in Trial profile
 */
bool llm_settings_is_trial(const llm_settings_t *settings);

#if CONFIG_LLM_TRIAL_ENABLE
/**
 * @brief Select Trial on a device with no saved LLM record
 *
 * @param[in,out] settings  Freshly initialized schema defaults
 */
void llm_settings_select_trial(llm_settings_t *settings);
#endif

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
 *        For Trial, supply the resolved base URL, auth type and key before linking.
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
