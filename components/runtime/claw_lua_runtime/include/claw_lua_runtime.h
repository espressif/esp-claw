/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Instance-owned Lua jobs. Public callers do not depend on lua.h.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "claw_execution_context.h"
#include "claw_hw_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_lua_runtime_t *claw_lua_runtime_handle_t;
#define CLAW_LUA_ERR_BUSY ((esp_err_t)0x7e01)
#define CLAW_LUA_JOB_ID_SIZE 17
#define CLAW_LUA_JOB_NAME_SIZE 32
#define CLAW_LUA_JOB_PATH_SIZE 256
typedef char claw_lua_job_id_t[CLAW_LUA_JOB_ID_SIZE];

typedef enum {
    CLAW_LUA_JOB_QUEUED,
    CLAW_LUA_JOB_RUNNING,
    CLAW_LUA_JOB_STOPPING,
    CLAW_LUA_JOB_DONE,
    CLAW_LUA_JOB_FAILED,
    CLAW_LUA_JOB_TIMEOUT,
    CLAW_LUA_JOB_STOPPED,
} claw_lua_job_status_t;

typedef void (*claw_lua_job_event_cb_t)(const char *job_id, claw_lua_job_status_t status, void *user_ctx);

typedef struct {
    size_t max_jobs;
    size_t max_concurrent; // Shared execution slots; Router also has one reserved slot.
    size_t max_script_bytes;
    size_t max_args_bytes;
    size_t max_vm_bytes;
    size_t max_result_bytes;
    size_t max_inline_result_bytes;
    size_t log_bytes;
    size_t result_storage_bytes;
    uint32_t result_ttl_seconds;
    uint32_t default_timeout_ms;
    uint32_t max_nested_depth;
    uint32_t task_stack_bytes;
    const char *system_root;
    const char *data_root;
    const char *results_dir;
    claw_hw_registry_handle_t hw_registry;
    claw_lua_job_event_cb_t on_job_event;
    void *user_ctx;
} claw_lua_runtime_config_t;

// Limits from this component's Kconfig (caller includes sdkconfig.h); roots, results_dir and hw_registry must be set.
#define CLAW_LUA_RUNTIME_DEFAULT_CONFIG()                                                                              \
    {                                                                                                                  \
        .max_jobs = CONFIG_CLAW_LUA_MAX_JOBS, .max_concurrent = CONFIG_CLAW_LUA_MAX_CONCURRENT,                        \
        .max_script_bytes = CONFIG_CLAW_LUA_MAX_SCRIPT_BYTES, .max_args_bytes = CONFIG_CLAW_LUA_MAX_ARGS_BYTES,        \
        .max_vm_bytes = CONFIG_CLAW_LUA_MAX_VM_BYTES, .max_result_bytes = CONFIG_CLAW_LUA_MAX_RESULT_BYTES,            \
        .max_inline_result_bytes = CONFIG_CLAW_LUA_INLINE_RESULT_BYTES, .log_bytes = CONFIG_CLAW_LUA_LOG_BYTES,        \
        .result_storage_bytes = CONFIG_CLAW_LUA_RESULT_STORAGE_BYTES,                                                  \
        .result_ttl_seconds = CONFIG_CLAW_LUA_RESULT_TTL_SECONDS, .default_timeout_ms = CONFIG_CLAW_LUA_DEFAULT_TIMEOUT_MS, \
        .max_nested_depth = CONFIG_CLAW_LUA_MAX_NESTED_DEPTH, .task_stack_bytes = CONFIG_CLAW_LUA_TASK_STACK_BYTES,    \
    }

typedef struct {
    const char *code;
    const char *path;
    const char *args_json;
    const char *name;
    const char *exclusive;
    uint32_t timeout_ms;
    // Explicit zero is cancel-only; omission uses the configured default.
    bool timeout_set;
    size_t max_inline_result_bytes;
    bool replace;
    // Successful submit transfers this one-shot callback to the runtime. It is
    // called at terminal status after VM cleanup, outside locks, with the job
    // pinned so reentrant get is safe. Rejected submissions never call it.
    // Keep bounded; must not stop/delete the runtime from this callback.
    claw_lua_job_event_cb_t on_complete;
    void *completion_ctx;
} claw_lua_request_t;

typedef struct {
    claw_lua_job_id_t job_id;
    claw_lua_job_status_t status;
    char *json;
    size_t length;
} claw_lua_job_snapshot_t;

esp_err_t claw_lua_runtime_create(const claw_lua_runtime_config_t *config, claw_lua_runtime_handle_t *out);
esp_err_t claw_lua_runtime_start(claw_lua_runtime_handle_t handle);
// Stop accepting jobs, request cancellation, and wait up to wait_ms for cleanup.
// On timeout the instance remains live and must not be deleted.
esp_err_t claw_lua_runtime_stop(claw_lua_runtime_handle_t handle, uint32_t wait_ms);
esp_err_t claw_lua_runtime_delete(claw_lua_runtime_handle_t handle);
esp_err_t claw_lua_runtime_submit(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request,
                                  const claw_execution_context_t *context, claw_lua_job_id_t out_id);
esp_err_t claw_lua_runtime_get(claw_lua_runtime_handle_t handle, const char *id_or_name,
                               const claw_execution_context_t *context, claw_lua_job_snapshot_t *out);
// Waits for completion up to wait_ms; a nonterminal snapshot is a normal receipt.
esp_err_t claw_lua_runtime_wait(claw_lua_runtime_handle_t handle, const char *id_or_name,
                                const claw_execution_context_t *context, uint32_t wait_ms, claw_lua_job_snapshot_t *out);
esp_err_t claw_lua_runtime_list(claw_lua_runtime_handle_t handle, const claw_execution_context_t *context,
                                char **out_json);
esp_err_t claw_lua_runtime_tail(claw_lua_runtime_handle_t handle, const char *id_or_name,
                                const claw_execution_context_t *context, uint64_t since, size_t max_bytes,
                                char **out_json);
esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t handle, const char *id_or_name,
                                  const claw_execution_context_t *context);
esp_err_t claw_lua_runtime_cancel_all(claw_lua_runtime_handle_t handle, const char *exclusive,
                                      const claw_execution_context_t *context);
// Bounded, synchronous read-only inspection on the caller task; does not consume
// a worker slot or create retained jobs. Host must quiesce calls before stop/delete.
typedef enum {
    CLAW_LUA_INSPECT_MODULES,
    CLAW_LUA_INSPECT_CHECK,
    CLAW_LUA_INSPECT_DISPLAY,
} claw_lua_inspect_t;
esp_err_t claw_lua_runtime_inspect(claw_lua_runtime_handle_t handle, claw_lua_inspect_t query,
                                   const char *args_json, const claw_execution_context_t *context, char **out_json);

void claw_lua_runtime_snapshot_free(claw_lua_job_snapshot_t *snapshot);
void claw_lua_runtime_buffer_free(void *buffer);
const char *claw_lua_job_status_name(claw_lua_job_status_t status);
bool claw_lua_job_status_terminal(claw_lua_job_status_t status);

#ifdef __cplusplus
}
#endif
