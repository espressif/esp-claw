/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "http_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Handle for the registered `http` Lua module
 *
 *        Owned by the Lua runtime; callers may borrow it to update the host allowlist until
 *        the runtime is deleted.
 */
typedef struct lua_http_module_t *lua_http_module_handle_t;

/**
 * @brief Register the `http` module with a Lua runtime
 *
 * @param[in]  runtime        Lua runtime handle
 * @param[in]  allowlist_csv  Initial comma-separated host allowlist string
 * @param[out] out            Borrowed module handle on success, cleared to NULL on error
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime, allowlist_csv, or out is NULL, or allowlist_csv exceeds buffer capacity
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `http` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_http_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv, lua_http_module_handle_t *out);

/**
 * @brief Update the host allowlist used by the `http` Lua module
 *
 * @param[in] handle         Borrowed HTTP module handle
 * @param[in] allowlist_csv  New comma-separated host allowlist string
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or allowlist_csv is NULL, or allowlist_csv exceeds buffer capacity
 */
esp_err_t lua_module_http_configure(lua_http_module_handle_t handle, const char *allowlist_csv);

#ifdef __cplusplus
}
#endif
