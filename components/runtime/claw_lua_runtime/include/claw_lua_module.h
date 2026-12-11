/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_runtime.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Per-VM exit cleanup callback invoked before lua_close()
 *
 * @param[in] L  Lua state being torn down
 */
typedef void (*claw_lua_exit_cleanup_fn_t)(lua_State *L);

/**
 * @brief Register a native Lua module in package.preload for all VMs
 *
 *        Must be called before claw_lua_runtime_start(). Module bindings and synchronous child VMs
 *        inherit the executing job context.
 *
 * @param[in] handle      Lua runtime handle
 * @param[in] name        Unique non-empty module name
 * @param[in] open        Lua loader function registered under package.preload[name]
 * @param[in] module_ctx  Optional context retrievable via claw_lua_module_context()
 * @param[in] delete_ctx  Optional destructor invoked with module_ctx during claw_lua_runtime_delete()
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, name (or empty), or open is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime has already been started, or name is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_lua_runtime_register_module(claw_lua_runtime_handle_t handle, const char *name,
                                           lua_CFunction open, void *module_ctx, void (*delete_ctx)(void *));

/**
 * @brief Register a cleanup callback executed when each VM exits
 *
 *        Duplicate registrations of the same function pointer are ignored.
 *        Must be called before claw_lua_runtime_start().
 *
 * @param[in] handle   Lua runtime handle
 * @param[in] cleanup  Cleanup callback to invoke on VM exit
 *
 * @return
 *       - ESP_OK                 On success, or cleanup is already registered
 *       - ESP_ERR_INVALID_ARG    handle or cleanup is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime has already been started
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_lua_runtime_register_cleanup(claw_lua_runtime_handle_t handle, claw_lua_exit_cleanup_fn_t cleanup);

/**
 * @brief Add a search directory for Lua require() module resolution
 *
 *        Each VM's package.path lists the entry script's directory, then these directories in
 *        registration order, as dir/?.lua;dir/?/init.lua. Directory must reside under system_root or data_root. Duplicate directories are ignored.
 *        Must be called before claw_lua_runtime_start().
 *
 * @param[in] handle     Lua runtime handle
 * @param[in] directory  Absolute directory path under system_root or data_root
 *
 * @return
 *       - ESP_OK                 On success, or directory is already registered
 *       - ESP_ERR_INVALID_ARG    handle is NULL or directory is disallowed
 *       - ESP_ERR_INVALID_STATE  Runtime has already been started
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_lua_runtime_add_package_path(claw_lua_runtime_handle_t handle, const char *directory);

/**
 * @brief Get the Lua runtime owning a managed Lua state
 *
 * @param[in] L  Lua state
 *
 * @return Runtime handle, or NULL if L is not managed by a runtime
 */
claw_lua_runtime_handle_t claw_lua_runtime_from_state(lua_State *L);

/**
 * @brief Get the trusted execution context bound to a managed Lua state
 *
 * @param[in] L  Lua state
 *
 * @return Borrowed execution context, or NULL if L is not managed
 */
const claw_execution_context_t *claw_lua_runtime_context(lua_State *L);

/**
 * @brief Gate a high-risk native API on user approval
 *
 *        A job started by a model tool call may use the API only when its request lists the API in
 *        approved_apis; jobs from other sources are trusted. Asynchronous child jobs do not inherit
 *        approvals. Call after every check that would reject the call anyway and before any side effect.
 *
 * @param[in] L    Lua state of a managed VM
 * @param[in] api  Qualified API name, such as "system.restart"
 *
 * @return 0 when the call may proceed; otherwise 2 after pushing nil and an approval_required error table
 */
int claw_lua_runtime_require_approval(lua_State *L, const char *api);

/**
 * @brief Look up the module context registered for a native module
 *
 * @param[in] L     Lua state of a managed VM
 * @param[in] name  Registered module name
 *
 * @return Registered module_ctx pointer, or NULL if not found or unmanaged
 */
void *claw_lua_module_context(lua_State *L, const char *name);

/**
 * @brief Check whether cancellation, deadline expiration or os.exit has ended a VM's work
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return
 *       - true   Cancellation requested, deadline reached or os.exit called
 *       - false  Still active, or L is not managed
 */
bool claw_lua_runtime_stop_requested(lua_State *L);

/**
 * @brief Raise the pending job termination error, or return if execution may continue
 *        Cancellation takes priority over the job deadline, then os.exit.
 *        Returns without raising for unmanaged states and during module cleanup.
 * @note Call only after releasing native locks, leases and temporary resources;
 *       never call from driver callbacks, close/finalizer or module cleanup paths.
 * @param[in] L  Valid Lua state
 */
void claw_lua_runtime_check_interrupt(lua_State *L);

/**
 * @brief Request cooperative cancellation of the executing VM and wake cancelled jobs
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return
 *       - true   Cancellation requested
 *       - false  L is not managed
 */
bool claw_lua_runtime_request_stop(lua_State *L);

/**
 * @brief Get the job ID of a managed Lua state
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Borrowed job ID string, or NULL if L is not managed
 */
const char *claw_lua_runtime_job_id(lua_State *L);

/**
 * @brief Get the script file path for a managed Lua state
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Borrowed request script path, or NULL for inline code or unmanaged VM
 */
const char *claw_lua_runtime_script_path(lua_State *L);

/**
 * @brief Get the inline result limit of a managed Lua state
 *
 *        Results whose JSON encoding exceeds this size are delivered as a result file reference.
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Effective per-job inline result bytes, or 0 if L is not managed
 */
size_t claw_lua_runtime_inline_result_limit(lua_State *L);

/**
 * @brief Clamp an operation timeout to the VM's remaining deadline
 *
 * @param[in] L             Lua state of a managed VM
 * @param[in] operation_ms  Requested operation timeout in milliseconds
 *
 * @return Remaining milliseconds capped at operation_ms, or 0 if cancelled or expired
 */
uint32_t claw_lua_runtime_remaining_ms(lua_State *L, uint32_t operation_ms);

/**
 * @brief Get the hardware ownership tag of the currently executing VM on this task
 *
 * @return Borrowed owner tag (`lua/job/<id>`), or NULL if no managed VM is active on this task
 */
const char *claw_lua_current_owner_tag(void);

/**
 * @brief Execute a synchronous child Lua VM on the parent's task
 *
 *        Shares the parent's cancellation token, deadline, and allocation budget, and never queues.
 *        Returns the same owned JSON result envelope as a job; caller frees *out_json with
 *        claw_lua_runtime_buffer_free().
 *
 * @param[in]  parent    Parent Lua state
 * @param[in]  request   Child script request
 * @param[out] out_json  Allocated result JSON envelope, NULL on failure
 *
 * @return
 *       - ESP_OK                Child executed and *out_json allocated
 *       - ESP_ERR_INVALID_ARG   parent is unmanaged, or request or out_json is NULL or invalid
 *       - ESP_ERR_INVALID_SIZE  Maximum nested depth reached
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t claw_lua_runtime_run_child(lua_State *parent, const claw_lua_request_t *request, char **out_json);

/**
 * @brief Start a detached asynchronous child Lua job
 *
 *        Creates a child job with its own cancellation token while inheriting parent cancellation,
 *        deadline, and allocation budget.
 *
 * @param[in]  parent   Parent Lua state
 * @param[in]  request  Child job request
 * @param[out] out_id   Assigned child job ID
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    parent is unmanaged, or request or out_id is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Parent stop requested, runtime is not started, or job ID collided
 *       - ESP_ERR_INVALID_SIZE   Maximum nested depth reached
 *       - ESP_ERR_NO_MEM         Out of memory or failed to create worker task
 *       - CLAW_LUA_ERR_BUSY      Job table full, concurrency limit reached, or name/exclusive conflict
 */
esp_err_t claw_lua_runtime_start_child(lua_State *parent, const claw_lua_request_t *request, claw_lua_job_id_t out_id);

/**
 * @brief Budget-accounted native buffer handle
 *
 *        Allocations count against the same VM budget as Lua allocations.
 *        claw_lua_buffer_new() pushes an owning userdata guard; keep it rooted on the Lua stack
 *        while using the handle. Release is idempotent and __gc/__close release it on Lua errors.
 */
typedef struct claw_lua_buffer_t *claw_lua_buffer_handle_t;

/**
 * @brief Allocate a new budget-accounted native buffer and push its owning userdata onto the stack
 *
 *        Raises a Lua error if L is not a managed VM or on Lua allocation failure.
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Native buffer handle owned by the userdata pushed at stack top
 */
claw_lua_buffer_handle_t claw_lua_buffer_new(lua_State *L);

/**
 * @brief Resize a budget-accounted native buffer
 *
 * @param[in] handle    Native buffer handle
 * @param[in] capacity  New buffer capacity in bytes; 0 frees backing memory
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  handle is NULL or already released
 *       - ESP_ERR_NO_MEM         Allocation failed or exceeded VM memory budget
 */
esp_err_t claw_lua_buffer_resize(claw_lua_buffer_handle_t handle, size_t capacity);

/**
 * @brief Get the backing data pointer of a native buffer
 *
 * @param[in] handle  Native buffer handle
 *
 * @return Backing memory pointer, or NULL when capacity is 0 or released
 */
void *claw_lua_buffer_data(claw_lua_buffer_handle_t handle);

/**
 * @brief Get the current capacity of a native buffer in bytes
 *
 * @param[in] handle  Native buffer handle
 *
 * @return Buffer capacity in bytes
 */
size_t claw_lua_buffer_capacity(claw_lua_buffer_handle_t handle);

/**
 * @brief Release a native buffer's backing memory and budget reference
 *
 *        Safe to call multiple times; NULL or already-released handles are ignored.
 *
 * @param[in] handle  Native buffer handle, NULL is ignored
 */
void claw_lua_buffer_release(claw_lua_buffer_handle_t handle);

/**
 * @brief Allocate a native buffer outside the VM budget while keeping a system memory reserve
 *
 *        For large buffers that need heap capabilities or alignment, or that outlive the call,
 *        such as image frames. Refuses an allocation that would leave less than
 *        CONFIG_CLAW_LUA_NATIVE_RESERVE_BYTES free in memory matching caps. The check reads the free size
 *        before allocating, so the reserve is best effort: concurrent allocations and heap overhead may
 *        dip into it. Before refusing, L
 *        collects garbage once so unreachable userdata release their buffers. Each allocation
 *        advances L's collector by its size. Collection may run finalizers, so call it from a Lua C
 *        function that keeps every value it uses rooted and holds no lock a finalizer may take.
 *        Free the buffer with heap_caps_free().
 *
 * @param[in] L          Lua state of the calling VM
 * @param[in] bytes      Buffer size in bytes
 * @param[in] alignment  Power-of-two alignment in bytes
 * @param[in] caps       Heap capabilities the memory must have
 *
 * @return Buffer pointer, or NULL when bytes is 0 or the memory is unavailable
 */
void *claw_lua_alloc_native(lua_State *L, size_t bytes, size_t alignment, uint32_t caps);

/**
 * @brief Push the standard `(nil, {code = ..., message = ...})` Lua module error pair
 *
 * @param[in] L        Lua state
 * @param[in] code     Machine-readable error code string
 * @param[in] message  Human-readable error message string
 *
 * @return Number of values pushed onto the Lua stack (always 2)
 */
int claw_lua_module_error(lua_State *L, const char *code, const char *message);

/**
 * @brief Check whether a Lua VM is permitted to access a filesystem path
 *
 *        Ordinary paths must stay within DATA/SYSTEM (writes only under DATA).
 *        Result files are read-only and scoped to their owner's session.
 *        Destructive recursive operations may not touch the result store.
 *
 * @param[in] L          Lua state of a managed VM
 * @param[in] path       Absolute canonical filesystem path
 * @param[in] write      True for write/mutating access, false for read-only access
 * @param[in] recursive  True for recursive tree operations
 *
 * @return
 *       - true   Access permitted
 *       - false  Access denied or path is non-canonical
 */
bool claw_lua_runtime_path_access(lua_State *L, const char *path, bool write, bool recursive);

/**
 * @brief Push a Lua array describing registered native modules and resolvable Lua libraries
 *
 *        Includes documentation paths when present. Raises a Lua error if L is unmanaged or
 *        discovery exceeds configured limits.
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Number of values pushed onto the Lua stack (always 1)
 */
int claw_lua_runtime_push_modules(lua_State *L);

/**
 * @brief Lua C API for syntax-checking inline code or a script file without executing it
 *
 *        Errors use the standard `(nil, detail)` return convention.
 *
 * @param[in] L  Lua state expecting a table with either `code` or `path`
 *
 * @return 1 on valid script, or 2 with `(nil, error_table)` on failure
 */
int claw_lua_runtime_check(lua_State *L);

/**
 * @brief Lua C API for querying registered hardware resources and ownership
 *
 *        Errors use the standard `(nil, detail)` return convention.
 *
 * @param[in] L  Lua state with optional resource key string at index 1
 *
 * @return 1 with resource array on success, or 2 with `(nil, error_table)` on failure
 */
int claw_lua_runtime_resources(lua_State *L);

/**
 * @brief Check whether a Lua VM's execution context may view a job
 *
 *        Reuses job management scope authority; does not grant control of the job.
 *
 * @param[in] L       Lua state of a managed VM
 * @param[in] job_id  Job ID or name selector
 *
 * @return
 *       - true   Job exists and is visible in the VM's scope
 *       - false  Job not found, not accessible, or allocation failed
 */
bool claw_lua_runtime_job_access(lua_State *L, const char *job_id);

/**
 * @brief Invoke a Lua function in protected mode with a bounded traceback error handler
 *
 *        On failure, leaves a bounded traceback string at the top of the Lua stack.
 *
 * @param[in] L         Lua state with function and arguments pushed on stack
 * @param[in] nargs     Number of arguments pushed above the function
 * @param[in] nresults  Expected number of return values, or LUA_MULTRET
 *
 * @return Lua call status code (LUA_OK on success, or LUA_ERR* on failure)
 */
int claw_lua_runtime_pcall(lua_State *L, int nargs, int nresults);

/**
 * @brief Append a job-scoped native diagnostic entry to the VM's log ring
 *
 * @note Never pass credentials or sensitive payloads.
 *
 * @param[in] L          Lua state of a managed VM
 * @param[in] operation  Short operation name; NULL is ignored
 * @param[in] message    Diagnostic message; NULL is ignored
 */
void claw_lua_runtime_log(lua_State *L, const char *operation, const char *message);

#ifdef __cplusplus
}
#endif
