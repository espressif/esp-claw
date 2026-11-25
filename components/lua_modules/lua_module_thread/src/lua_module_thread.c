/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_thread.h"

#include "claw_lua_module.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
void lua_module_thread_push_benchmark(lua_State *L);
#endif

#define LUA_MODULE_THREAD_NAME "thread"

int luaopen_thread(lua_State *L)
{
    lua_newtable(L);
    lua_module_thread_register_job_funcs(L);
    lua_module_thread_push_ipc(L);
    lua_setfield(L, -2, "ipc");
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
    lua_module_thread_push_benchmark(L);
    lua_setfield(L, -2, "benchmark");
#endif

    lua_module_thread_push_sync(L);
    lua_setfield(L, -2, "sync");

    return 1;
}

esp_err_t lua_module_thread_register(claw_lua_runtime_handle_t runtime)
{
    void *registry = NULL;
    esp_err_t err = thread_sync_create(&registry);
    if (err != ESP_OK) {
        return err;
    }
    err = claw_lua_runtime_register_module(runtime, LUA_MODULE_THREAD_NAME, luaopen_thread, registry, thread_sync_destroy);
    if (err != ESP_OK) {
        thread_sync_destroy(registry);
        return err;
    }
    return claw_lua_runtime_register_cleanup(runtime, thread_sync_cleanup);
}

CLAW_LUA_MODULE_DEFINE(lua_module_thread_desc, "thread", lua_module_thread_register);
