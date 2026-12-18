/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "claw_lua_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Module installer callback invoked during boot-time registration
 *
 * @param[in] runtime  Target Lua runtime handle
 * @param[in] ctx      Borrowed service handle supplied to claw_lua_module_registry_add()
 *
 * @return
 *       - ESP_OK  Module registered successfully
 *       - Others  Registration error
 */
typedef esp_err_t (*claw_lua_module_install_fn_t)(claw_lua_runtime_handle_t runtime, void *ctx);

/**
 * @brief Module descriptor exported by each Lua module component
 *
 *        Descriptors are borrowed by the registry and must have static storage duration.
 */
typedef struct {
    const char *id;                       /*!< Unique module ID, used in logs */
    claw_lua_module_install_fn_t install; /*!< Registers the module; ctx is the service handle given to add */
} claw_lua_module_desc_t;

/**
 * @brief Define a static module descriptor for a module whose registration only needs the runtime
 *
 * @param desc_name    Exported descriptor symbol name
 * @param module_id    Unique module ID string literal
 * @param register_fn  Function with signature `esp_err_t register_fn(claw_lua_runtime_handle_t)`
 */
#define CLAW_LUA_MODULE_DEFINE(desc_name, module_id, register_fn)                      \
    static esp_err_t desc_name##_install(claw_lua_runtime_handle_t runtime, void *ctx) \
    {                                                                                  \
        (void)ctx;                                                                     \
        return register_fn(runtime);                                                   \
    }                                                                                  \
    const claw_lua_module_desc_t desc_name = {.id = module_id, .install = desc_name##_install}

/**
 * @brief Boot-time Lua module registry handle
 *
 *        Tracks firmware-compiled Lua modules for one-shot installation into a runtime.
 *        Not thread-safe: the owner must add and install from one task.
 */
typedef struct claw_lua_module_registry_t *claw_lua_module_registry_handle_t;

/**
 * @brief Create an empty Lua module registry
 *
 * @param[out] ret_handle  Created registry handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_lua_module_registry_create(claw_lua_module_registry_handle_t *ret_handle);

/**
 * @brief Delete a Lua module registry
 *
 * @param[in] handle  Registry handle, NULL is ignored
 *
 * @return
 *       - ESP_OK  On success, or handle is NULL
 */
esp_err_t claw_lua_module_registry_delete(claw_lua_module_registry_handle_t handle);

/**
 * @brief Add a module descriptor and its borrowed service handle to the registry
 *
 *        Module IDs must be unique; adding is rejected after claw_lua_module_registry_install().
 *
 * @param[in] handle  Registry handle
 * @param[in] desc    Static-duration module descriptor with non-empty id and non-NULL install
 * @param[in] ctx     Optional borrowed service handle passed to desc->install()
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, desc, desc->id (or empty), or desc->install is NULL
 *       - ESP_ERR_INVALID_STATE  Registry already installed, or desc->id already added
 *       - ESP_ERR_NO_MEM         Out of memory growing the entry table
 */
esp_err_t claw_lua_module_registry_add(claw_lua_module_registry_handle_t handle, const claw_lua_module_desc_t *desc,
                                       void *ctx);

/**
 * @brief Install every added module once into a runtime, stopping at the first failure
 *
 *        Installs modules in insertion order. Borrowed service handles are cleared afterwards
 *        regardless of outcome.
 *
 * @param[in] handle   Registry handle
 * @param[in] runtime  Target Lua runtime handle
 *
 * @return
 *       - ESP_OK                 All modules installed
 *       - ESP_ERR_INVALID_ARG    handle or runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Already installed
 *       - Others                 First error returned by a module's install callback
 */
esp_err_t claw_lua_module_registry_install(claw_lua_module_registry_handle_t handle,
                                           claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
