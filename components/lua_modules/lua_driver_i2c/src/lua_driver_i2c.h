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
#include "driver/i2c_master.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Open the Lua I2C driver module
 *
 *        Creates the I2C bus and device metatables and pushes the "i2c" module table onto the Lua stack.
 *
 * @param[in,out] L  Lua state
 *
 * @return Number of values pushed onto the Lua stack (1, the module table)
 */
int luaopen_i2c(lua_State *L);

/**
 * @brief Register the Lua I2C driver module with a runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    runtime is NULL
 *       - ESP_ERR_INVALID_STATE  Runtime is frozen or the "i2c" module is already registered
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_driver_i2c_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Static module descriptor for the Lua I2C driver module
 *
 *        Pass to claw_lua_module_registry_add() during boot-time module installation.
 */
extern const claw_lua_module_desc_t lua_driver_i2c_desc;

/**
 * @brief Opaque handle referencing a Lua I2C master bus userdata
 */
typedef struct lua_driver_i2c_bus *lua_driver_i2c_bus_handle_t;

/**
 * @brief Acquire a reference to the I2C master bus from a Lua bus userdata
 *
 *        Validates the i2c.bus userdata at stack position index (raising a Lua error if invalid or closed)
 *        and increments its active device count so the bus cannot be closed while referenced.
 *
 * @note The caller must retain the Lua bus userdata until lua_driver_i2c_unref_bus() is called.
 *
 * @param[in,out] L      Lua state
 * @param[in]     index  Lua stack index of the i2c.bus userdata
 * @param[out]    port   I2C port number of the bus, must not be NULL
 * @param[out]    owner  Bus owner handle to pass to lua_driver_i2c_unref_bus(), must not be NULL
 *
 * @return Underlying ESP-IDF I2C master bus handle
 */
i2c_master_bus_handle_t lua_driver_i2c_ref_bus(lua_State *L, int index, int *port, lua_driver_i2c_bus_handle_t *owner);

/**
 * @brief Release a bus reference acquired by lua_driver_i2c_ref_bus()
 *
 * @param[in] owner  Bus owner handle, NULL is ignored
 */
void lua_driver_i2c_unref_bus(lua_driver_i2c_bus_handle_t owner);

#ifdef __cplusplus
}
#endif
