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

/**
 * @brief Open the "http_server" Lua module library
 *
 * @param[in] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_http_server(lua_State *L);

/**
 * @brief Register the "http_server" Lua module on a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_http_server_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Module registry descriptor for "http_server"
 */
extern const claw_lua_module_desc_t lua_module_http_server_desc;

/**
 * @brief Handle an HTTP request for static assets under `/lua/<app_id>/`
 *
 * @param[in] req  Incoming ESP HTTP server request
 *
 * @return
 *       - ESP_OK          Response sent
 *       - ESP_ERR_NO_MEM  Out of memory allocating transfer buffer
 *       - ESP_FAIL        Failed while streaming file chunks
 *       - Others          Error from httpd_resp_send_err() or httpd_resp_send_chunk()
 */
esp_err_t lua_module_http_server_handle_static(httpd_req_t *req);

/**
 * @brief Dispatch an HTTP API request under `/api/lua/<app_id>/` to a Lua app
 *
 * @param[in] req  Incoming ESP HTTP server request (GET or POST)
 *
 * @return
 *       - ESP_OK          Response sent
 *       - ESP_ERR_NO_MEM  Out of memory allocating request state or semaphore
 *       - Others          Error from httpd_resp_send(), httpd_resp_sendstr(), or httpd_resp_send_err()
 */
esp_err_t lua_module_http_server_handle_api(httpd_req_t *req);

#ifdef __cplusplus
}
#endif
