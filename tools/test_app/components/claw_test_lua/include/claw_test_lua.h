/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "claw_hw_registry.h"
#include "claw_lua_runtime.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Declare the start/end symbols of a script embedded with EMBED_TXTFILES
 *
 * @param symbol File name with '.' replaced by '_', for example json_roundtrip_lua
 */
#define CLAW_TEST_LUA_EMBEDDED(symbol)                                    \
    extern const char symbol##_start[] asm("_binary_" #symbol "_start"); \
    extern const char symbol##_end[] asm("_binary_" #symbol "_end")

/**
 * @brief Initializer for a claw_test_lua_script_t entry from an embedded script
 */
#define CLAW_TEST_LUA_SCRIPT(file, symbol) {.name = (file), .start = symbol##_start, .end = symbol##_end}

/**
 * @brief Embedded Lua script staged into the fixture directory before each case
 */
typedef struct {
    const char *name;  /*!< File name inside the fixture directory */
    const char *start; /*!< First byte of the embedded script */
    const char *end;   /*!< One past the last byte, including the NUL that EMBED_TXTFILES appends */
} claw_test_lua_script_t;

/**
 * @brief Register the modules under test on a runtime that has not been started yet
 */
typedef esp_err_t (*claw_test_lua_install_t)(claw_lua_runtime_handle_t runtime, void *ctx);

/**
 * @brief Per-case Lua fixture configuration
 */
typedef struct {
    const claw_test_lua_script_t *scripts; /*!< Scripts to stage, or NULL */
    size_t script_count;                   /*!< Number of entries in scripts */
    claw_test_lua_install_t install;       /*!< Module registration callback, or NULL */
    void *install_ctx;                     /*!< Borrowed context passed to install */
    const claw_hw_resource_config_t *hw_resources; /*!< Resources for a per-case registry, valid until end(); NULL for none */
    size_t hw_resource_count;                      /*!< Number of entries in hw_resources */
    uint32_t job_timeout_ms;                       /*!< Job deadline and wait budget; 0 uses the fixture default */
    uint32_t task_stack_bytes;                     /*!< Job stack size in bytes; 0 uses the fixture default */
} claw_test_lua_config_t;

/**
 * @brief Stage the scripts and start a Lua runtime rooted at the runner's per-case root
 *
 * Both runtime roots and the CLAW_PATH_DATA / CLAW_PATH_SYSTEM paths point at the runner root; claw_paths_set()
 * clears space providers, so register one after this call. Call from claw_test_case_setup(). The fixture is owned by the Unity task; the helpers below assert with Unity and
 * must not be called from other tasks.
 *
 * @param[in] config Fixture configuration
 */
void claw_test_lua_begin(const claw_test_lua_config_t *config);

/**
 * @brief Stop and delete the runtime started by claw_test_lua_begin()
 *
 * Call from claw_test_case_teardown(); does nothing when no runtime is running. It does not assert: once a case has
 * failed, every Unity assertion aborts. A stop/delete failure retains the runtime and registry;
 * callers must retry successfully before releasing services borrowed by jobs.
 *
 * @return
 *       - ESP_OK on success (or when no runtime was started)
 *       - Others error from runtime stop/delete or hardware registry teardown
 */
esp_err_t claw_test_lua_end(void);

/**
 * @brief Get the running fixture runtime
 *
 * @return Runtime handle, or NULL outside a case
 */
claw_lua_runtime_handle_t claw_test_lua_runtime(void);

/**
 * @brief Get the execution context used for every fixture job
 *
 * @return Service execution context
 */
const claw_execution_context_t *claw_test_lua_context(void);

/**
 * @brief Build the absolute path of a staged script or of another file in the fixture directory
 *
 * @param[in]  name Relative file name
 * @param[out] out  Output buffer
 * @param[in]  size Output buffer size
 */
void claw_test_lua_path(const char *name, char *out, size_t size);

/**
 * @brief Wait for a submitted job and assert its terminal status and result
 *
 * @param[in] id       Job id returned by claw_lua_runtime_submit()
 * @param[in] expected Expected terminal status
 * @param[in] fragment Substring the result JSON must contain, or NULL
 */
void claw_test_lua_wait(const claw_lua_job_id_t id, claw_lua_job_status_t expected, const char *fragment);

/**
 * @brief Submit inline Lua code without waiting, for cases that act while the job runs
 *
 * @param[in]  code      Lua source
 * @param[in]  args_json JSON object passed as args, or NULL
 * @param[out] id        Job ID to pass to claw_test_lua_wait()
 */
void claw_test_lua_submit_code(const char *code, const char *args_json, claw_lua_job_id_t id);

/**
 * @brief Run inline Lua code and assert its terminal status and result
 *
 * @param[in] code      Lua source
 * @param[in] args_json JSON object passed as args, or NULL
 * @param[in] expected  Expected terminal status
 * @param[in] fragment  Substring the result JSON must contain, or NULL
 */
void claw_test_lua_expect_code(const char *code, const char *args_json, claw_lua_job_status_t expected, const char *fragment);

/**
 * @brief Run a staged script and assert its terminal status and result
 *
 * @param[in] name      Staged script name
 * @param[in] args_json JSON object passed as args, or NULL
 * @param[in] expected  Expected terminal status
 * @param[in] fragment  Substring the result JSON must contain, or NULL
 */
void claw_test_lua_expect_file(const char *name, const char *args_json, claw_lua_job_status_t expected, const char *fragment);

/**
 * @brief Run a model job with an approval handler and require successful completion
 * @param[in] code  Lua source
 * @param[in] approval  Approval handler for validated operations
 */
void claw_test_lua_expect_operation(const char *code, claw_lua_approval_cb_t approval);

#ifdef __cplusplus
}
#endif
