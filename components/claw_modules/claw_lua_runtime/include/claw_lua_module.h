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
uint32_t claw_lua_runtime_remaining_ms(lua_State *L, uint32_t operation_ms);
const char *claw_lua_current_owner_tag(void);
// Returns the same owned result envelope as a job. Executes on the parent's
// task, sharing cancellation, deadline and allocation budget; never queues.
esp_err_t claw_lua_runtime_run_child(lua_State *parent, const claw_lua_request_t *request, char **out_json);

// Detached child: own cancellation token, inherited parent cancellation/deadline/budget.
esp_err_t claw_lua_runtime_start_child(lua_State *parent, const claw_lua_request_t *request, claw_lua_job_id_t out_id);
