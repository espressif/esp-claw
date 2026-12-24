/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "esp_err.h"
#include "lua.h"
#include "wifi_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Settings owner that persists and applies new station credentials for wifi.connect()
 *
 *        Both callbacks run in the calling Lua job and must not block.
 */
typedef struct {
    /**
     * @brief Start saving and applying station credentials
     *
     * @param[in]  ctx        Connector context
     * @param[in]  ssid       Station SSID, 1..32 bytes
     * @param[in]  password   Station password, empty for an open network
     * @param[out] operation  Operation ID passed to poll()
     *
     * @return ESP_OK when accepted, ESP_ERR_INVALID_STATE while another settings change is running, or another error
     */
    esp_err_t (*submit)(void *ctx, const char *ssid, const char *password, uint32_t *operation);

    /**
     * @brief Report the state of a submitted operation
     *
     * @param[in]  ctx        Connector context
     * @param[in]  operation  Operation ID returned by submit()
     * @param[out] done       True once the operation finished
     * @param[out] result     Once done, ESP_OK or the apply error, e.g. ESP_ERR_WIFI_PASSWORD from
     *                        wifi_manager_apply_settings(). Failed switches restore the prior network, first enrollment keeps retrying
     *
     * @return ESP_OK, or ESP_ERR_NOT_FOUND when a later operation replaced it
     */
    esp_err_t (*poll)(void *ctx, uint32_t operation, bool *done, esp_err_t *result);

    void *ctx; /*!< Passed to both callbacks; must outlive the Lua runtime */
} lua_module_wifi_connector_t;

/**
 * @brief Application integrations of the "wifi" module
 */
typedef struct {
    wifi_manager_handle_t wifi;            /*!< Borrowed Wi-Fi manager; required and must outlive the Lua runtime */
    lua_module_wifi_connector_t connector; /*!< Optional; wifi.connect() exists only when submit and poll are set */
} lua_module_wifi_config_t;

/**
 * @brief Open the "wifi" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_wifi(lua_State *L);

/**
 * @brief Register the "wifi" Lua module
 *
 * @param[in] runtime  Lua runtime handle
 * @param[in] config   Integrations copied at registration
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or config->wifi is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_wifi_register(claw_lua_runtime_handle_t runtime, const lua_module_wifi_config_t *config);

/**
 * @brief Module registry descriptor for "wifi"
 *
 *        Bind ctx to a const lua_module_wifi_config_t that stays valid until installation.
 */
extern const claw_lua_module_desc_t lua_module_wifi_desc;

#ifdef __cplusplus
}
#endif
