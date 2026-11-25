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

/**
 * @brief Lua C module loader for the `thread` module
 *
 *        Pushes the module table containing job helpers, `ipc`, `sync`, and (when enabled)
 *        `benchmark`.
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int luaopen_thread(lua_State *L);

/**
 * @brief Register the `thread` module and its exit cleanup hook with a Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or `thread` is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_module_thread_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Static Lua module descriptor for the `thread` module
 */
extern const claw_lua_module_desc_t lua_module_thread_desc;

/**
 * @brief Push the `thread.sync` subtable onto the Lua stack
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1)
 */
int lua_module_thread_push_sync(lua_State *L);

/**
 * @brief Populate the table at the top of the Lua stack with thread job functions
 *
 * @param[in,out] L  Lua state with the target module table at stack top
 */
void lua_module_thread_register_job_funcs(lua_State *L);

/**
 * @brief Allocate the synchronization primitive registry used by `thread.sync`
 *
 * @param[out] out  Allocated registry context, set to NULL on failure; must not be NULL
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 */
esp_err_t thread_sync_create(void **out);

/**
 * @brief Delete all synchronization primitives and free a `thread.sync` registry context
 *
 * @param[in] ctx  Registry context created by thread_sync_create(), NULL is ignored
 */
void thread_sync_destroy(void *ctx);

/**
 * @brief Release any `thread.sync` mutex locks still owned by an exiting Lua state
 *
 * @param[in,out] L  Exiting Lua state
 */
void thread_sync_cleanup(lua_State *L);

/**
 * @brief Register IPC metatables and push the `thread.ipc` subtable onto the Lua stack
 *
 * @param[in,out] L  Lua state
 */
void lua_module_thread_push_ipc(lua_State *L);

/**
 * @brief Lua C function returning the send allocation count of a named `thread.sync` queue
 *
 * @note Defined only when CONFIG_CLAW_THREAD_IPC_BENCHMARK is enabled.
 *
 * @param[in,out] L  Lua state with the queue name at stack index 1
 *
 * @return Number of Lua return values pushed (1 count on success, or 2 values `nil, "not_found"`)
 */
int thread_sync_benchmark_allocations(lua_State *L);

/**
 * @brief Submit a child Lua job with optional IPC inbox, stream, and watch configuration
 *
 *        Reads optional `inbox`, `watch`, and `stream_bytes` fields from the Lua options table
 *        at stack index 3, attaches a watch userdata to receipt when requested, and delegates to
 *        claw_lua_ipc_start().
 *
 * @param[in,out] L        Lua state
 * @param[in]     request  Child Lua job request descriptor
 * @param[in]     receipt  Lua stack index of the receipt table receiving the optional `watch` field
 * @param[out]    id       Buffer receiving the assigned job ID
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_ipc_start()
 */
esp_err_t lua_module_thread_submit(lua_State *L, const claw_lua_request_t *request, int receipt, claw_lua_job_id_t id);

#ifdef __cplusplus
}
#endif
