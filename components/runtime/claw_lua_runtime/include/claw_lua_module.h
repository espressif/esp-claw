/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Module bindings and synchronous child VMs inherit the executing job context.
#pragma once
#include "claw_lua_runtime.h"
#include "lua.h"

typedef void (*claw_lua_exit_cleanup_fn_t)(lua_State *L);
esp_err_t claw_lua_runtime_register_module(claw_lua_runtime_handle_t handle, const char *name,
                                           lua_CFunction open, void *module_ctx, void (*delete_ctx)(void *));
esp_err_t claw_lua_runtime_register_cleanup(claw_lua_runtime_handle_t handle, claw_lua_exit_cleanup_fn_t cleanup);
esp_err_t claw_lua_runtime_add_package_path(claw_lua_runtime_handle_t handle, const char *directory);
claw_lua_runtime_handle_t claw_lua_runtime_from_state(lua_State *L);
const claw_execution_context_t *claw_lua_runtime_context(lua_State *L);
void *claw_lua_module_context(lua_State *L, const char *name);
bool claw_lua_runtime_stop_requested(lua_State *L);
bool claw_lua_runtime_request_stop(lua_State *L);
const char *claw_lua_runtime_job_id(lua_State *L);
// Borrowed request path for this VM; NULL for inline code.
const char *claw_lua_runtime_script_path(lua_State *L);
uint32_t claw_lua_runtime_remaining_ms(lua_State *L, uint32_t operation_ms);
const char *claw_lua_current_owner_tag(void);
// Returns the same owned result envelope as a job. Executes on the parent's
// task, sharing cancellation, deadline and allocation budget; never queues.
esp_err_t claw_lua_runtime_run_child(lua_State *parent, const claw_lua_request_t *request, char **out_json);

// Detached child: own cancellation token, inherited parent cancellation/deadline/budget.
esp_err_t claw_lua_runtime_start_child(lua_State *parent, const claw_lua_request_t *request, claw_lua_job_id_t out_id);

// Native response buffers count against the same budget as Lua allocations.
// new pushes an owning userdata guard. Keep it rooted while using the handle;
// release is idempotent, and __gc releases it on a Lua allocation error.
typedef struct claw_lua_buffer_t *claw_lua_buffer_handle_t;
claw_lua_buffer_handle_t claw_lua_buffer_new(lua_State *L);
esp_err_t claw_lua_buffer_resize(claw_lua_buffer_handle_t handle, size_t capacity);
void *claw_lua_buffer_data(claw_lua_buffer_handle_t handle);
size_t claw_lua_buffer_capacity(claw_lua_buffer_handle_t handle);
void claw_lua_buffer_release(claw_lua_buffer_handle_t handle);
int claw_lua_module_error(lua_State *L, const char *code, const char *message);
// Ordinary paths stay within DATA/SYSTEM. Result files are read-only and scoped
// to their owner's session. Destructive tree operations may not touch the store.
bool claw_lua_runtime_path_access(lua_State *L, const char *path, bool write, bool recursive);
// Pushes registered native modules and resolvable Lua libraries, with doc paths.
int claw_lua_runtime_push_modules(lua_State *L);
// Agent development APIs; errors use the ordinary nil/detail convention.
int claw_lua_runtime_check(lua_State *L);
int claw_lua_runtime_diagnostics(lua_State *L);
int claw_lua_runtime_resources(lua_State *L);
int claw_lua_runtime_capabilities(lua_State *L);
// Scope checks reuse job management authority. Does not grant control of a job.
bool claw_lua_runtime_job_access(lua_State *L, const char *job_id);
// Protected callbacks retain a bounded traceback on the stack on failure.
int claw_lua_runtime_pcall(lua_State *L, int nargs, int nresults);
// Append job-scoped native diagnostics. Never pass credentials or payloads.
void claw_lua_runtime_log(lua_State *L, const char *operation, const char *message);
