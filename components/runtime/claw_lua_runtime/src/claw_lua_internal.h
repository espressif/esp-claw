/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Private VM/job boundary; neither side exposes its owning object layout.
#pragma once
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "claw_lua_value.h"
#include "claw_lua_wait.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

#ifdef CONFIG_CLAW_LUA_MAX_OPEN_FILES
#define CLAW_LUA_MAX_OPEN_FILES CONFIG_CLAW_LUA_MAX_OPEN_FILES
#else
#define CLAW_LUA_MAX_OPEN_FILES 4
#endif

typedef struct claw_lua_budget_t *claw_lua_budget_handle_t;
typedef struct claw_lua_scope_t *claw_lua_scope_handle_t;
typedef struct claw_lua_hw_dispatch_t *claw_lua_hw_dispatch_handle_t;
// script_output is true for the script's stdout/stderr and false for native diagnostics.
typedef void (*claw_lua_log_fn)(void *ctx, const char *text, size_t length, bool script_output);
typedef enum {
    CLAW_LUA_VM_OK,
    CLAW_LUA_VM_SCRIPT_ERROR,
    CLAW_LUA_VM_BUSINESS_ERROR,
    CLAW_LUA_VM_RESULT_ERROR,
    CLAW_LUA_VM_STOPPED,
    CLAW_LUA_VM_TIMEOUT,
} claw_lua_vm_outcome_t;

// Owned by the root job task, borrowed only by its synchronous VM stack.
typedef struct {
    claw_lua_approval_cb_t poll;
    void *ctx;
    int64_t waited_us;
    const char *failure;
} claw_lua_approval_t;

typedef struct {
    claw_lua_runtime_handle_t runtime;
    const claw_lua_request_t *request;
    const claw_execution_context_t *context;
    const char *job_id;
    claw_lua_scope_handle_t scope;
    int64_t deadline_us;
    claw_lua_budget_handle_t budget;
    claw_lua_ipc_handle_t ipc;
    const char *app_id;
    const char *app_instance;
    bool background;
    claw_lua_approval_t *approval;
    unsigned depth;
    claw_lua_log_fn log;
    void *log_ctx;
    claw_lua_value_write_fn write;
    void *write_ctx;
} claw_lua_vm_call_t;

claw_lua_budget_handle_t claw_lua_budget_create(size_t limit);
void claw_lua_budget_retain(claw_lua_budget_handle_t budget);
void claw_lua_budget_release(claw_lua_budget_handle_t budget);
claw_lua_vm_outcome_t claw_lua_vm_execute(const claw_lua_vm_call_t *call, char **error);
const claw_lua_vm_call_t *claw_lua_vm_call(lua_State *L);
// Ends the job with a process-style exit status; never returns.
int claw_lua_vm_exit(lua_State *L, int status);
// Opens the standard libraries with the job's standard streams; the caller keeps owning the streams.
void claw_lua_stdlib_open(lua_State *L, FILE *input, FILE *output, FILE *error);
// Lexical half of the runtime path policy: an absolute canonical name, since FAT ignores case and
// trailing dots/spaces and has no links. Root membership is checked separately.
static inline bool claw_lua_path_canonical(const char *path)
{
    if (!path || path[0] != '/' || strstr(path, "..") || strchr(path, '\\') || strstr(path, "//") ||
            strstr(path, "/./") || strchr(path, '~')) {
        return false;
    }
    size_t length = strlen(path);
    if (length > 1 && (path[length - 1] == '/' || (path[length - 1] == '.' && path[length - 2] == '/'))) {
        return false;
    }
    for (const char *part = path + 1; *part;) {
        size_t bytes = strcspn(part, "/");
        if (!bytes || part[bytes - 1] == '.' || part[bytes - 1] == ' ') {
            return false;
        }
        part += bytes;
        if (*part) {
            ++part;
        }
    }
    return true;
}
// Runtime-wide slots for files opened through Lua io.
bool claw_lua_runtime_file_reserve(claw_lua_runtime_handle_t handle);
void claw_lua_runtime_file_release(claw_lua_runtime_handle_t handle);
// The VM closes files still tracked at exit, so a script replacing the file finalizer cannot leak them.
void claw_lua_vm_file_track(lua_State *L, FILE *file);
void claw_lua_vm_file_untrack(lua_State *L, FILE *file);

const claw_lua_runtime_config_t *claw_lua_runtime_config(claw_lua_runtime_handle_t handle);
void claw_lua_runtime_load_modules(claw_lua_runtime_handle_t handle, lua_State *L);
bool claw_lua_runtime_cleanup_modules(claw_lua_runtime_handle_t handle, lua_State *L);
bool claw_lua_runtime_path_allowed(claw_lua_runtime_handle_t handle, const char *path);
// Writable directory for os.tmpname files, or NULL when the runtime has none.
const char *claw_lua_runtime_temp_root(lua_State *L);
// Lua module backing os.execute and io.popen, or NULL when commands are disabled.
const char *claw_lua_runtime_command_module(lua_State *L);
esp_err_t claw_lua_runtime_execute_child(const claw_lua_vm_call_t *parent,
                                         const claw_lua_request_t *request, char **out_json);

SemaphoreHandle_t claw_lua_runtime_scope_lock(claw_lua_runtime_handle_t handle);
claw_lua_waker_handle_t claw_lua_waker_create(void);
bool claw_lua_waker_sleep_until(claw_lua_waker_handle_t waker, int64_t deadline_us);
claw_lua_scope_handle_t claw_lua_scope_create(SemaphoreHandle_t tree_lock, claw_lua_scope_handle_t parent);
void claw_lua_scope_release(claw_lua_scope_handle_t scope);
void claw_lua_scope_cancel(claw_lua_scope_handle_t scope);
bool claw_lua_scope_cancelled(claw_lua_scope_handle_t scope);
claw_lua_waker_handle_t claw_lua_scope_waker(claw_lua_scope_handle_t scope);
claw_lua_guard_t *claw_lua_vm_guard_head(lua_State *L);
int claw_lua_wait_open(lua_State *L);
esp_err_t claw_lua_ipc_create(claw_lua_budget_handle_t budget, claw_lua_waker_handle_t waker,
                              const claw_lua_ipc_config_t *config,
                              claw_lua_ipc_handle_t observer, claw_lua_ipc_handle_t *out);
void claw_lua_ipc_finish(claw_lua_ipc_handle_t endpoint);
void claw_lua_ipc_publish_terminal(claw_lua_ipc_handle_t endpoint);
bool claw_lua_ipc_pinned(claw_lua_ipc_handle_t endpoint);
claw_lua_runtime_handle_t claw_lua_current_runtime(void);
bool claw_lua_vm_cleaning(lua_State *L);
esp_err_t claw_lua_hw_dispatch_create(claw_lua_hw_dispatch_handle_t *out);
void claw_lua_hw_dispatch_delete(claw_lua_hw_dispatch_handle_t handle);
claw_lua_hw_dispatch_handle_t claw_lua_runtime_hw_dispatch(claw_lua_runtime_handle_t handle);

void *claw_lua_budget_resize(claw_lua_budget_handle_t budget, void *pointer, size_t old_size, size_t new_size);
