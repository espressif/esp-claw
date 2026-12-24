/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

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

/**
 * @brief Instance-owned Lua job runtime handle
 *
 *        Manages bounded Lua jobs, budgets, cancellation, and result storage.
 *        Public callers do not depend on lua.h.
 */
typedef struct claw_lua_runtime_t *claw_lua_runtime_handle_t;

/**
 * @brief Error returned when job slots, concurrency limits, or exclusive/name locks are saturated
 */
#define CLAW_LUA_ERR_BUSY ((esp_err_t)0x7e01)

/**
 * @brief Buffer size in bytes for a null-terminated Lua job ID (16 hex digits + NUL)
 */
#define CLAW_LUA_JOB_ID_SIZE 17

/**
 * @brief Maximum buffer size in bytes for a job name or exclusive key including NUL
 */
#define CLAW_LUA_JOB_NAME_SIZE 32

/**
 * @brief Maximum buffer size in bytes for a script file path including NUL
 */
#define CLAW_LUA_JOB_PATH_SIZE 256

/**
 * @brief Null-terminated Lua job identifier string
 */
typedef char claw_lua_job_id_t[CLAW_LUA_JOB_ID_SIZE];

/**
 * @brief Lifecycle state of a Lua job
 */
typedef enum {
    CLAW_LUA_JOB_QUEUED,   /*!< Accepted and waiting for worker task startup */
    CLAW_LUA_JOB_RUNNING,  /*!< Currently executing in a Lua VM */
    CLAW_LUA_JOB_STOPPING, /*!< Cancellation requested; awaiting VM exit */
    CLAW_LUA_JOB_DONE,     /*!< Completed successfully (terminal) */
    CLAW_LUA_JOB_FAILED,   /*!< Terminated with a script, business, or result error (terminal) */
    CLAW_LUA_JOB_TIMEOUT,  /*!< Terminated because execution deadline expired (terminal) */
    CLAW_LUA_JOB_STOPPED,  /*!< Terminated due to cancellation (terminal) */
} claw_lua_job_status_t;

/** @brief Selector semantics for looking up a retained job in the caller's scope */
typedef enum {
    CLAW_LUA_JOB_BY_ID = 0,   /*!< Match only the generated ID */
    CLAW_LUA_JOB_BY_NAME = 1, /*!< Match the newest retained job with this exact name */
} claw_lua_job_selector_t;

/** @brief Infer selector kind from user-facing CLI/tool input (16 hex digits denote an ID) */
static inline claw_lua_job_selector_t claw_lua_job_selector_guess(const char *input)
{
    if (!input) {
        return CLAW_LUA_JOB_BY_NAME;
    }
    size_t i = 0;
    for (; i < CLAW_LUA_JOB_ID_SIZE - 1; ++i) {
        unsigned char c = (unsigned char)input[i];
        bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
        if (!hex) {
            return CLAW_LUA_JOB_BY_NAME;
        }
    }
    return input[i] == '\0' ? CLAW_LUA_JOB_BY_ID : CLAW_LUA_JOB_BY_NAME;
}

/** @brief Caller-owned identity and status, with no JSON or borrowed runtime pointers */
typedef struct {
    claw_lua_job_id_t job_id;     /*!< Stable ID for subsequent operations */
    claw_lua_job_status_t status; /*!< Status at lookup time */
} claw_lua_job_state_t;

/**
 * @brief Job status transition callback
 *
 * @param[in] job_id    Job ID string
 * @param[in] status    New job status
 * @param[in] user_ctx  Caller-supplied context pointer
 */
typedef void (*claw_lua_job_event_cb_t)(const char *job_id, claw_lua_job_status_t status, void *user_ctx);

/**
 * @brief Poll one approval on the VM task, outside runtime locks and before on_complete
 *
 * @param[in] api  Operation name, or NULL to withdraw a pending request
 * @param[in] args_json  Validated arguments, borrowed for this poll, or NULL on withdrawal
 * @param[in] ctx  Borrowed completion_ctx, possibly NULL
 * @return
 *       - ESP_OK  Allow this invocation once
 *       - ESP_ERR_NOT_FINISHED  Poll again for the same invocation
 *       - Others  Deny the operation
 */
typedef esp_err_t (*claw_lua_approval_cb_t)(const char *api, const char *args_json, void *ctx);

/**
 * @brief Lua runtime configuration
 */
typedef struct {
    size_t max_jobs;                        /*!< Maximum retained job records (1..64; must exceed max_concurrent) */
    size_t max_concurrent;                  /*!< Shared execution slots; Router also has one reserved slot */
    size_t max_script_bytes;                /*!< Maximum inline or file script size in bytes */
    size_t max_args_bytes;                  /*!< Maximum args_json size in bytes */
    size_t max_vm_bytes;                    /*!< Per-job VM and native buffer memory budget in bytes */
    size_t max_result_bytes;                /*!< Maximum serialized result JSON size in bytes */
    size_t max_inline_result_bytes;         /*!< Max inline result size before spilling to a result file */
    size_t log_bytes;                       /*!< Per-job circular log buffer size in bytes */
    size_t result_storage_bytes;            /*!< Total disk quota for spilled result files in bytes */
    uint32_t result_ttl_seconds;            /*!< Lifetime of spilled result files in seconds */
    uint32_t default_timeout_ms;            /*!< Default job timeout in milliseconds when omitted */
    uint32_t max_nested_depth;              /*!< Maximum child VM nesting depth */
    uint32_t task_stack_bytes;              /*!< Worker task stack size in bytes (minimum 8192) */
    const char *system_root;                /*!< Read-only SYSTEM filesystem root path (required) */
    const char *data_root;                  /*!< Writable DATA filesystem root path (required) */
    const char *temp_root;                  /*!< Optional writable root for os.tmpname files; NULL disables it */
    const char *results_dir;                /*!< Writable subdirectory under data_root for result files (required) */
    const char *command_module;             /*!< Optional Lua module whose execute(command) returning stdout, stderr and
                                                 status backs os.execute and io.popen; NULL disables both */
    claw_hw_registry_handle_t hw_registry;  /*!< Optional borrowed hardware registry handle */
    claw_lua_job_event_cb_t on_job_event;   /*!< Optional callback invoked on job status transitions */
    void *user_ctx;                         /*!< User context passed to on_job_event */
} claw_lua_runtime_config_t;

/**
 * @brief Default Lua runtime configuration populated from component Kconfig options
 *
 *        Caller must include sdkconfig.h and explicitly set system_root, data_root,
 *        results_dir, and hw_registry.
 */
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

/**
 * @brief Job submission request parameters
 *
 *        Exactly one of code or path must be non-NULL.
 */
typedef struct {
    const char *code;                      /*!< Inline Lua source code, or NULL when using path */
    const char *path;                      /*!< Absolute script path under SYSTEM or DATA, or NULL when using code */
    const char *args_json;                 /*!< Optional JSON object string decoded into global `args` */
    const char *name;                      /*!< Optional job name selector (< CLAW_LUA_JOB_NAME_SIZE bytes) */
    const char *exclusive;                 /*!< Optional mutual-exclusion key (< CLAW_LUA_JOB_NAME_SIZE bytes) */
    uint32_t timeout_ms;                   /*!< Job timeout in milliseconds when timeout_set is true */
    bool timeout_set;                      /*!< True to apply timeout_ms (0 means cancel-only); false uses default */
    size_t max_inline_result_bytes;        /*!< Optional per-job inline result cap; 0 uses runtime default */
    bool replace;                          /*!< True to cancel conflicting active name/exclusive job while returning busy */
    claw_lua_job_event_cb_t on_complete;   /*!< Optional one-shot completion callback transferred on successful submit.
                                                Called at terminal status after VM cleanup, outside locks, with the job
                                                pinned so reentrant get is safe; rejected submissions never call it.
                                                Keep bounded and never stop or delete the runtime from this callback */
    void *completion_ctx;                  /*!< Context passed to on_complete */
    claw_lua_approval_cb_t on_approval;    /*!< Optional interactive host. Shared only with synchronous child VMs */
    bool capture_output;                   /*!< True to keep up to log_bytes of the job's stdout/stderr, half head and
                                                half tail, and report it as `output` in the terminal snapshot */
} claw_lua_request_t;

/**
 * @brief Owned snapshot of a Lua job's state and JSON envelope
 *
 *        Release with claw_lua_runtime_snapshot_free().
 */
typedef struct {
    claw_lua_job_id_t job_id;     /*!< Job ID */
    claw_lua_job_status_t status; /*!< Job status at snapshot time */
    char *json;                   /*!< Allocated JSON status/result envelope */
    size_t length;                /*!< Length of json in bytes excluding NUL */
} claw_lua_job_snapshot_t;

/**
 * @brief Create a Lua runtime instance in the stopped state
 *
 * @param[in]  config  Runtime configuration; strings are copied, hw_registry is borrowed
 * @param[out] out     Created runtime handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config, out, paths, or numeric limits are invalid
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from result store or hardware timer dispatch creation
 */
esp_err_t claw_lua_runtime_create(const claw_lua_runtime_config_t *config, claw_lua_runtime_handle_t *out);

/**
 * @brief Freeze module/path registrations and begin accepting jobs
 *
 * @param[in] handle  Lua runtime handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 */
esp_err_t claw_lua_runtime_start(claw_lua_runtime_handle_t handle);

/**
 * @brief Stop accepting jobs, cancel active work, and wait for cleanup
 *
 * @note On ESP_ERR_TIMEOUT the runtime remains live and must not be deleted.
 *
 * @param[in] handle   Lua runtime handle
 * @param[in] wait_ms  Maximum time to wait for active jobs to finish, in milliseconds
 *
 * @return
 *       - ESP_OK               All active jobs finished
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Active jobs did not exit within wait_ms
 */
esp_err_t claw_lua_runtime_stop(claw_lua_runtime_handle_t handle, uint32_t wait_ms);

/**
 * @brief Delete a stopped Lua runtime and release all retained jobs, modules, and result files
 *
 * @param[in] handle  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is still started or has active jobs
 */
esp_err_t claw_lua_runtime_delete(claw_lua_runtime_handle_t handle);

/**
 * @brief Return the runtime's default job timeout in milliseconds
 *
 * @param[in] handle  Lua runtime handle, or NULL
 * @return Default timeout in milliseconds, or 0 when handle is NULL
 */
uint32_t claw_lua_runtime_default_timeout_ms(claw_lua_runtime_handle_t handle);

/**
 * @brief Submit an asynchronous Lua job
 *
 * @param[in]  handle   Lua runtime handle
 * @param[in]  request  Job request parameters
 * @param[in]  context  Trusted execution context copied for the job
 * @param[out] out_id   Assigned job ID
 *
 * @return
 *       - ESP_OK                 Job accepted
 *       - ESP_ERR_INVALID_ARG    handle, request, context, or out_id is NULL or invalid
 *       - ESP_ERR_INVALID_STATE  Runtime is not started or job ID collided
 *       - ESP_ERR_NO_MEM         Out of memory or worker task creation failed
 *       - CLAW_LUA_ERR_BUSY      Job table full, concurrency limit reached, or name/exclusive conflict
 */
esp_err_t claw_lua_runtime_submit(claw_lua_runtime_handle_t handle, const claw_lua_request_t *request,
                                  const claw_execution_context_t *context, claw_lua_job_id_t out_id);

/**
 * @brief Resolve a job and read its state without allocating a snapshot
 *
 *        Resolve a name once and use the returned ID for cancellation and waiting.
 *        The record is not pinned. Eviction makes that ID return ESP_ERR_NOT_FOUND.
 *
 * @param[in]  handle    Lua runtime handle
 * @param[in]  kind      CLAW_LUA_JOB_BY_ID or CLAW_LUA_JOB_BY_NAME
 * @param[in]  key       Non-empty selector value
 * @param[in]  context   Caller execution context for ownership scoping
 * @param[out] out       Resolved ID and status on success
 * @return
 *       - ESP_OK               Job found
 *       - ESP_ERR_INVALID_ARG  Invalid handle, selector, context or output pointer
 *       - ESP_ERR_NOT_FOUND    No matching job visible in context
 */
esp_err_t claw_lua_runtime_job_state(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                     const claw_execution_context_t *context, claw_lua_job_state_t *out);

/**
 * @brief Retrieve a snapshot of a job by explicit ID or name
 *
 *        Caller must free out with claw_lua_runtime_snapshot_free().
 *
 * @param[in]  handle   Lua runtime handle
 * @param[in]  kind     CLAW_LUA_JOB_BY_ID or CLAW_LUA_JOB_BY_NAME
 * @param[in]  key      Non-empty selector value
 * @param[in]  context  Caller execution context for ownership scoping
 * @param[out] out      Populated job snapshot
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, kind, key, context, or out is NULL or invalid
 *       - ESP_ERR_NOT_FOUND    No matching job visible in context
 *       - ESP_ERR_NO_MEM       Out of memory formatting snapshot JSON
 */
esp_err_t claw_lua_runtime_get(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                               const claw_execution_context_t *context, claw_lua_job_snapshot_t *out);

/**
 * @brief Wait for a job to reach terminal status up to wait_ms and return its snapshot
 *
 *        A nonterminal snapshot after wait_ms elapses is a normal receipt returned with ESP_OK.
 *        Caller must free out with claw_lua_runtime_snapshot_free().
 *
 * @param[in]  handle   Lua runtime handle
 * @param[in]  kind     CLAW_LUA_JOB_BY_ID or CLAW_LUA_JOB_BY_NAME, resolved once for the entire wait
 * @param[in]  key      Non-empty selector value
 * @param[in]  context  Caller execution context for ownership scoping
 * @param[in]  wait_ms  Maximum time to poll for completion, in milliseconds
 * @param[out] out      Populated job snapshot
 *
 * @return
 *       - ESP_OK               Snapshot captured (terminal or nonterminal after wait_ms)
 *       - ESP_ERR_INVALID_ARG  handle, kind, key, context, or out is NULL or invalid
 *       - ESP_ERR_NOT_FOUND    No matching job visible in context
 *       - ESP_ERR_NO_MEM       Out of memory formatting snapshot JSON
 */
esp_err_t claw_lua_runtime_wait(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                const claw_execution_context_t *context, uint32_t wait_ms, claw_lua_job_snapshot_t *out);

/**
 * @brief List all jobs visible to the caller context as a JSON array
 *
 *        Caller must free *out_json with claw_lua_runtime_buffer_free().
 *
 * @param[in]  handle    Lua runtime handle
 * @param[in]  context   Caller execution context for ownership scoping
 * @param[out] out_json  Allocated JSON array string, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, context, or out_json is NULL or invalid
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_lua_runtime_list(claw_lua_runtime_handle_t handle, const claw_execution_context_t *context,
                                char **out_json);

/**
 * @brief Read incremental log output from a job's circular log buffer as JSON
 *
 *        Caller must free *out_json with claw_lua_runtime_buffer_free().
 *
 * @param[in]  handle     Lua runtime handle
 * @param[in]  kind       CLAW_LUA_JOB_BY_ID or CLAW_LUA_JOB_BY_NAME
 * @param[in]  key        Non-empty selector value
 * @param[in]  context    Caller execution context for ownership scoping
 * @param[in]  since      Byte sequence offset to read from
 * @param[in]  max_bytes  Maximum log bytes to return (must be > 0; capped at log_bytes)
 * @param[out] out_json   Allocated JSON log response, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, kind, key, context, or out_json is NULL/invalid, or max_bytes is 0
 *       - ESP_ERR_NOT_FOUND    No matching job visible in context
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_lua_runtime_tail(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                const claw_execution_context_t *context, uint64_t since, size_t max_bytes,
                                char **out_json);

/**
 * @brief Request cancellation of a single job and optionally capture its snapshot atomically
 *
 * @param[in]  handle        Lua runtime handle
 * @param[in]  kind          CLAW_LUA_JOB_BY_ID or CLAW_LUA_JOB_BY_NAME
 * @param[in]  key           Non-empty selector value
 * @param[in]  context       Caller execution context for ownership scoping
 * @param[out] out_snapshot  Optional snapshot captured under the same lock; free with claw_lua_runtime_snapshot_free()
 *
 * @return
 *       - ESP_OK               Job found and cancellation requested (or already terminal)
 *       - ESP_ERR_INVALID_ARG  handle, kind, key, or context is NULL or invalid
 *       - ESP_ERR_NOT_FOUND    No matching job visible in context
 *       - ESP_ERR_NO_MEM       Out of memory formatting out_snapshot; cancellation already took effect and
 *                              job_id/status remain populated when out_snapshot is non-NULL
 */
esp_err_t claw_lua_runtime_cancel(claw_lua_runtime_handle_t handle, claw_lua_job_selector_t kind, const char *key,
                                  const claw_execution_context_t *context, claw_lua_job_snapshot_t *out_snapshot);

/**
 * @brief Request cancellation of all active jobs visible in context
 *
 * @param[in] handle     Lua runtime handle
 * @param[in] exclusive  Optional exclusive key filter; NULL cancels all matching jobs in scope
 * @param[in] context    Caller execution context for ownership scoping
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or context is NULL or invalid
 */
esp_err_t claw_lua_runtime_cancel_all(claw_lua_runtime_handle_t handle, const char *exclusive,
                                      const claw_execution_context_t *context);

/**
 * @brief Built-in read-only inspection queries for claw_lua_runtime_inspect()
 */
typedef enum {
    CLAW_LUA_INSPECT_MODULES, /*!< Query available modules and runtime limits */
    CLAW_LUA_INSPECT_CHECK,   /*!< Syntax-check inline code or a script path without executing it */
    CLAW_LUA_INSPECT_DISPLAY, /*!< Probe display module availability and state */
} claw_lua_inspect_t;

/**
 * @brief Run a bounded, synchronous read-only inspection query on the caller task
 *
 *        Does not consume a worker slot or create retained jobs. Caller must free *out_json
 *        with claw_lua_runtime_buffer_free().
 *
 * @note Host must quiesce inspection calls before stopping or deleting the runtime.
 *
 * @param[in]  handle     Lua runtime handle
 * @param[in]  query      Built-in inspection query selector
 * @param[in]  args_json  Optional JSON arguments object; NULL defaults to `{}`
 * @param[in]  context    Trusted execution context
 * @param[out] out_json   Allocated JSON result envelope, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, query, context, or out_json is NULL or invalid
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_lua_runtime_inspect(claw_lua_runtime_handle_t handle, claw_lua_inspect_t query,
                                   const char *args_json, const claw_execution_context_t *context, char **out_json);

/**
 * @brief Free heap memory owned by a job snapshot and zero the struct
 *
 * @param[in,out] snapshot  Job snapshot to free, NULL is ignored
 */
void claw_lua_runtime_snapshot_free(claw_lua_job_snapshot_t *snapshot);

/**
 * @brief Free a JSON buffer returned by Lua runtime APIs
 *
 * @param[in] buffer  Allocated buffer pointer, NULL is ignored
 */
void claw_lua_runtime_buffer_free(void *buffer);

/**
 * @brief Convert a job status enum value to its lowercase name string
 *
 * @param[in] status  Job status value
 *
 * @return Static status name string, or `"invalid"` for unknown values
 */
const char *claw_lua_job_status_name(claw_lua_job_status_t status);

/**
 * @brief Check whether a job status is terminal
 *
 * @param[in] status  Job status value
 *
 * @return
 *       - true   Status is DONE, FAILED, TIMEOUT, or STOPPED
 *       - false  Status is nonterminal or invalid
 */
bool claw_lua_job_status_terminal(claw_lua_job_status_t status);

#ifdef __cplusplus
}
#endif
