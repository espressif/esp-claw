/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

int luaopen_thread(lua_State *L);
esp_err_t lua_module_thread_register(claw_lua_runtime_handle_t runtime);
extern const claw_lua_module_desc_t lua_module_thread_desc;

int lua_module_thread_push_sync(lua_State *L);
void lua_module_thread_register_job_funcs(lua_State *L);
esp_err_t thread_sync_create(void **out);
void thread_sync_destroy(void *ctx);
void thread_sync_cleanup(lua_State *L);
void lua_module_thread_push_ipc(lua_State *L);
int thread_sync_benchmark_allocations(lua_State *L);
esp_err_t lua_module_thread_submit(lua_State *L, const claw_lua_request_t *request, int receipt, claw_lua_job_id_t id);

#ifdef __cplusplus
}
#endif
