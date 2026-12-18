/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "claw_lua_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Configuration for the `llm_inspect` image inference backend
 */
typedef struct {
    const char *api_key;          /*!< API key string; required unless auth_type is `"none"` */
    const char *backend_type;     /*!< Backend identifier (`"openai_compatible"`, `"openai_responses"`, or `"anthropic_compatible"`) */
    const char *model;            /*!< Model identifier */
    const char *base_url;         /*!< Base HTTP/HTTPS endpoint URL */
    const char *auth_type;        /*!< Authentication scheme (e.g. `"bearer"`, `"api-key"`, `"none"`); NULL/empty selects backend default */
    const char *max_tokens_field; /*!< JSON property name for token limit; NULL/empty defaults to `"max_tokens"` */
    uint32_t timeout_ms;          /*!< Inference HTTP timeout in milliseconds (<= INT_MAX); 0 uses default */
    uint32_t max_tokens;          /*!< Maximum response tokens; 0 uses default */
    size_t image_max_bytes;       /*!< Maximum input image size in bytes; 0 uses default */
    bool supports_vision;         /*!< True if the configured profile supports vision inference */
    bool image_remote_url_only;   /*!< True if the backend rejects local image uploads */
} llm_inspect_config_t;

/**
 * @brief Handle for the registered `llm_inspect` Lua module
 *
 *        Owned by the registered module; the application may borrow it until runtime deletion.
 */
typedef struct lua_llm_inspect_t *lua_llm_inspect_handle_t;

/**
 * @brief Register the `llm_inspect` module with a Lua runtime
 *
 * @param[in]  runtime     Lua runtime handle
 * @param[in]  config      Initial backend configuration; all-empty credential/endpoint fields leave inference unconfigured
 * @param[out] out_handle  Borrowed module handle on success, cleared to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime, config, or out_handle is NULL, timeout_ms > INT_MAX, or required fields are missing
 *       - ESP_ERR_NOT_SUPPORTED  config->backend_type is unsupported
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `llm_inspect` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_llm_inspect_register(claw_lua_runtime_handle_t runtime,
                                          const llm_inspect_config_t *config, lua_llm_inspect_handle_t *out_handle);

/**
 * @brief Replace the active backend configuration of the `llm_inspect` module
 *
 *        All-empty api_key, backend_type, base_url, and model fields disable image inference.
 *        An in-flight call continues using its snapshot and releases the previous configuration
 *        upon completion.
 *
 * @param[in] handle  Borrowed `llm_inspect` module handle
 * @param[in] config  New backend configuration
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or config is NULL, timeout_ms > INT_MAX, or required fields are missing
 *       - ESP_ERR_NOT_SUPPORTED  config->backend_type is unsupported
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_llm_inspect_configure(lua_llm_inspect_handle_t handle, const llm_inspect_config_t *config);

#ifdef __cplusplus
}
#endif
