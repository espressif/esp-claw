/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "esp_err.h"
#include "lua.h"
#include "settings_schema.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Application callbacks backing the unified Lua "settings" module
 */
typedef struct {
    const settings_field_t *(*find_public)(void *ctx, const char *name);
    esp_err_t (*read_public)(void *ctx, const char *name, char *out, size_t capacity);
    esp_err_t (*foreach_public)(void *ctx, void (*cb)(const settings_field_t *field, const char *value, void *arg), void *arg);
    void (*foreach_schema)(void *ctx, void (*cb)(const settings_field_t *field, void *arg), void *arg);
    esp_err_t (*submit)(void *ctx, cJSON *patch, uint32_t *operation);
    esp_err_t (*poll)(void *ctx, uint32_t operation, bool *done, esp_err_t *result);
    void *ctx; /*!< Borrowed settings coordinator; must outlive the Lua runtime */
} lua_module_settings_config_t;

/**
 * @brief Lua module entry point for `require("settings")`
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_settings(lua_State *L);

/**
 * @brief Register the `settings` Lua module on a runtime instance
 *
 * @param[in] runtime  Target Lua runtime handle
 * @param[in] config   Callback table copied by the module; `config->ctx` is borrowed
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG on missing callbacks, or ESP_ERR_NO_MEM
 */
esp_err_t lua_module_settings_register(claw_lua_runtime_handle_t runtime, const lua_module_settings_config_t *config);

extern const claw_lua_module_desc_t lua_module_settings_desc;

#ifdef __cplusplus
}
#endif
