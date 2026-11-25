/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_module.h"
#include "web_search_settings.h"
typedef struct {
    const char *provider;
    const char *api_key;
} lua_module_web_search_config_t;
typedef struct lua_search_module_t *lua_search_module_handle_t;
esp_err_t lua_module_web_search_register(claw_lua_runtime_handle_t runtime, const lua_module_web_search_config_t *config, lua_search_module_handle_t *out);
esp_err_t lua_module_web_search_configure(lua_search_module_handle_t handle, const lua_module_web_search_config_t *config);
