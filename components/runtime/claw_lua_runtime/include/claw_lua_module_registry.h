/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Lua modules compiled into the firmware and their boot-time installation into one runtime.
#pragma once

#include "esp_err.h"
#include "claw_lua_runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef esp_err_t (*claw_lua_module_install_fn_t)(claw_lua_runtime_handle_t runtime, void *ctx);

/**
 * @brief Module descriptor exported by each Lua module component.
 *
 *        Descriptors are borrowed by the registry and must have static storage.
 */
typedef struct {
    const char *id;                       /*!< Unique module id, used in logs */
    claw_lua_module_install_fn_t install; /*!< Registers the module; ctx is the service handle given to add */
} claw_lua_module_desc_t;

/**
 * @brief Define a descriptor for a module whose registration only needs the runtime.
 */
#define CLAW_LUA_MODULE_DEFINE(desc_name, module_id, register_fn)                      \
    static esp_err_t desc_name##_install(claw_lua_runtime_handle_t runtime, void *ctx) \
    {                                                                                  \
        (void)ctx;                                                                     \
        return register_fn(runtime);                                                   \
    }                                                                                  \
    const claw_lua_module_desc_t desc_name = {.id = module_id, .install = desc_name##_install}

/**
 * @brief Boot-time module list. Not thread-safe: the owner adds and installs from one task.
 */
typedef struct claw_lua_module_registry_t *claw_lua_module_registry_handle_t;

esp_err_t claw_lua_module_registry_create(claw_lua_module_registry_handle_t *ret_handle);
esp_err_t claw_lua_module_registry_delete(claw_lua_module_registry_handle_t handle);

/**
 * @brief Add a module with the borrowed service handle passed to its install function.
 *
 *        Ids must be unique; adding is rejected after install.
 */
esp_err_t claw_lua_module_registry_add(claw_lua_module_registry_handle_t handle, const claw_lua_module_desc_t *desc,
                                       void *ctx);

/**
 * @brief Install every added module once, in insertion order, stopping at the first failure.
 *
 *        Service handles are released afterwards, whatever the result.
 */
esp_err_t claw_lua_module_registry_install(claw_lua_module_registry_handle_t handle,
                                           claw_lua_runtime_handle_t runtime);

#ifdef __cplusplus
}
#endif
