/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_module.h"
#include "http_settings.h"
typedef struct lua_http_module_t *lua_http_module_handle_t;
esp_err_t lua_module_http_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv, lua_http_module_handle_t *out);
esp_err_t lua_module_http_configure(lua_http_module_handle_t handle, const char *allowlist_csv);
