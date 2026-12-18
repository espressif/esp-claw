/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "web_search_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Runtime configuration for the `web_search` Lua module
 */
typedef struct {
    const char *provider; /*!< Provider name: `"brave"`, `"bocha"`, or `"tavily"` */
    const char *api_key;  /*!< Provider API key (< 320 bytes); empty string leaves search unconfigured */
} lua_module_web_search_config_t;

/**
 * @brief Handle for the registered `web_search` Lua module
 *
 *        Owned by the Lua runtime; callers may borrow it to update credentials until runtime
 *        deletion.
 */
typedef struct lua_search_module_t *lua_search_module_handle_t;

/**
 * @brief Register the `web_search` module with a Lua runtime
 *
 * @param[in]  runtime  Lua runtime handle
 * @param[in]  config   Initial provider and API key configuration
 * @param[out] out      Borrowed module handle on success, cleared to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime, config, out, provider, or api_key is NULL, provider is unknown, or api_key exceeds capacity
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `web_search` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_web_search_register(claw_lua_runtime_handle_t runtime, const lua_module_web_search_config_t *config, lua_search_module_handle_t *out);

/**
 * @brief Update the active search provider and API key of the `web_search` module
 *
 * @param[in] handle  Borrowed web search module handle
 * @param[in] config  New provider and API key configuration
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, config, provider, or api_key is NULL, provider is unknown, or api_key exceeds capacity
 */
esp_err_t lua_module_web_search_configure(lua_search_module_handle_t handle, const lua_module_web_search_config_t *config);

#ifdef __cplusplus
}
#endif
