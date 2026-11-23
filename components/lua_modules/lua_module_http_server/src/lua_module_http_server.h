/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#include "esp_err.h"
#include "esp_http_server.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_http_server(lua_State *L);
esp_err_t lua_module_http_server_register(claw_lua_runtime_handle_t runtime);
extern const claw_lua_module_desc_t lua_module_http_server_desc;

esp_err_t lua_module_http_server_handle_static(httpd_req_t *req);
esp_err_t lua_module_http_server_handle_api(httpd_req_t *req);

#ifdef __cplusplus
}
#endif
