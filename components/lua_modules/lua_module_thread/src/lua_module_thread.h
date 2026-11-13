/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_thread(lua_State *L);
esp_err_t lua_module_thread_register(claw_lua_runtime_handle_t runtime);

int lua_module_thread_push_sync(lua_State *L);
void lua_module_thread_register_job_funcs(lua_State *L);
esp_err_t thread_sync_create(void **out);
void thread_sync_destroy(void *ctx);
void thread_sync_cleanup(lua_State *L);

#ifdef __cplusplus
}
#endif
