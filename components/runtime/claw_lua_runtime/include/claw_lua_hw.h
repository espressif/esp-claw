/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "claw_hw_registry.h"
#include "claw_lua_wait.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "lauxlib.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Hardware resource lease held by a Lua binding
 */
typedef struct {
    claw_hw_registry_handle_t registry; /*!< Hardware registry owning the claim */
    claw_hw_claim_id_t id;              /*!< Claim ID, or CLAW_HW_CLAIM_INVALID when empty */
} claw_lua_hw_lease_t;

/**
 * @brief Get the hardware registry bound to a Lua VM
 *
 * @param[in] L  Lua state of a managed VM
 *
 * @return Hardware registry handle, or NULL if L is not managed, has no registry, or is in cleanup
 */
claw_hw_registry_handle_t claw_lua_hw_get_registry(lua_State *L);

/**
 * @brief Claim hardware resources through the VM's hardware registry
 *
 * @param[in]     L      Lua state of a managed VM
 * @param[in,out] lease  Empty lease populated with the registry and claim ID on success
 * @param[in]     owner  Owner label recorded in the registry, or NULL to use the active VM owner tag
 * @param[in]     keys   Array of canonical hardware resource keys
 * @param[in]     count  Number of entries in keys
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_STATE  lease is NULL, already holds a claim, or registry is unavailable
 *       - Others                 Error from claw_hw_registry_claim()
 */
esp_err_t claw_lua_hw_claim(lua_State *L, claw_lua_hw_lease_t *lease, const char *owner, const char *const *keys, size_t count);

/**
 * @brief Release a previously claimed hardware lease
 *
 *        Resets lease->id to CLAW_HW_CLAIM_INVALID and lease->registry to NULL on success.
 *
 * @param[in,out] lease  Hardware lease to release; NULL or empty lease is a no-op
 *
 * @return
 *       - ESP_OK  On success, or lease is NULL or already empty
 *       - Others  Error from claw_hw_registry_release()
 */
esp_err_t claw_lua_hw_release(claw_lua_hw_lease_t *lease);

/**
 * @brief Claim a single GPIO pin through the VM's hardware registry
 *
 * @param[in]     L      Lua state of a managed VM
 * @param[in,out] lease  Empty lease populated on success
 * @param[in]     owner  Owner label recorded in the registry, or NULL to use the active VM owner tag
 * @param[in]     gpio   GPIO pin number
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    gpio cannot be formatted as a valid GPIO key
 *       - ESP_ERR_INVALID_STATE  lease is NULL, already holds a claim, or registry is unavailable
 *       - Others                 Error from claw_hw_registry_claim()
 */
esp_err_t claw_lua_hw_claim_gpio(lua_State *L, claw_lua_hw_lease_t *lease, const char *owner, int gpio);

/**
 * @brief Run a short SDK operation on the ESP_TIMER_TASK context
 *
 *        Serializes timer-backed SDK calls with their ESP_TIMER_TASK callbacks.
 *
 * @note Call from ordinary managed VM tasks only; must not be nested or called from ESP_TIMER_TASK or an ISR.
 *
 * @param[in] operation  Callback to execute on the timer task
 * @param[in] arg        Argument passed to operation
 *
 * @return
 *       - ESP_OK                 operation returned ESP_OK
 *       - ESP_ERR_INVALID_STATE  operation is NULL, no managed runtime is bound to the current task, or locking failed
 *       - Others                 Error from esp_timer_start_once() or operation
 */
esp_err_t claw_lua_hw_timer_call(esp_err_t (*operation)(void *), void *arg);

/**
 * @brief Read and validate an integer argument within [min, max]
 *
 * @param[in] L     Lua state
 * @param[in] idx   Stack index of argument
 * @param[in] min   Minimum allowed integer value
 * @param[in] max   Maximum allowed integer value
 * @param[in] what  Field or parameter name for error reporting
 *
 * @return Validated lua_Integer within [min, max]
 */
lua_Integer claw_lua_hw_check_int_range(lua_State *L, int idx, lua_Integer min, lua_Integer max, const char *what);

/**
 * @brief Read an optional strict boolean field from a Lua options table
 *
 * @param[in] L            Lua state
 * @param[in] table_idx    Stack index of options table
 * @param[in] name         Field name
 * @param[in] default_val  Default value when field is nil or absent
 *
 * @return Boolean value of the field, or default_val when absent
 */
bool claw_lua_hw_opt_bool_field(lua_State *L, int table_idx, const char *name, bool default_val);

/**
 * @brief Read an optional finite floating-point field within [min, max] from a Lua options table
 *
 * @param[in] L            Lua state
 * @param[in] table_idx    Stack index of options table
 * @param[in] name         Field name
 * @param[in] default_val  Default value when field is nil or absent
 * @param[in] min          Minimum allowed finite value
 * @param[in] max          Maximum allowed finite value
 *
 * @return Validated finite value within [min, max]
 */
double claw_lua_hw_opt_finite_range(lua_State *L, int table_idx, const char *name,
                                    double default_val, double min, double max);

/**
 * @brief Validate that all keys in a Lua options table are strings in allowed_keys
 *
 * @param[in] L             Lua state
 * @param[in] table_idx     Stack index of options table
 * @param[in] allowed_keys  NULL-terminated array of allowed string key names
 * @param[in] what          Caller prefix for error messages
 */
void claw_lua_hw_check_table_keys(lua_State *L, int table_idx, const char *const *allowed_keys, const char *what);

/**
 * @brief Raise a Lua error if err != ESP_OK
 *
 * @param[in] L    Lua state
 * @param[in] err  ESP-IDF result code
 * @param[in] op   Operation prefix for the error message
 */
void claw_lua_hw_check_err(lua_State *L, esp_err_t err, const char *op);

/**
 * @brief Destructor callback invoked by close, __close, __gc, or VM cleanup guard
 */
typedef esp_err_t (*claw_lua_hw_destroy_fn_t)(void *ud);

/**
 * @brief Common lifecycle header embedded at offset 0 of managed driver userdata
 */
typedef struct {
    claw_lua_guard_t guard;            /*!< VM teardown guard node */
    claw_lua_hw_destroy_fn_t destroy;  /*!< Driver-specific cleanup callback */
    const char *mt_name;               /*!< Metatable name used for errors and guard kind */
    bool closing;                      /*!< True once handle teardown has started or completed */
} claw_lua_hw_handle_t;

/**
 * @brief Static mutex lazily initialized across tasks via __atomic operations
 */
typedef struct {
    StaticSemaphore_t buf;
    SemaphoreHandle_t handle;
    int state;
} claw_lua_hw_once_mutex_t;

/**
 * @brief Initialize a handle header and attach mt_name as metatable to the stack-top userdata
 */
void claw_lua_hw_handle_init(lua_State *L, claw_lua_hw_handle_t *h, const char *mt_name,
                             claw_lua_hw_destroy_fn_t destroy);

/**
 * @brief Attach the handle's cleanup guard to the active Lua VM
 */
void claw_lua_hw_handle_attach(lua_State *L, claw_lua_hw_handle_t *h);

/**
 * @brief Validate a userdata handle at idx and raise if closed or invalid
 */
void *claw_lua_hw_check_handle(lua_State *L, int idx, const char *mt_name);

/**
 * @brief Register a metatable with __index, methods, and optional wait.any() adapter
 */
void claw_lua_hw_register_metatable(lua_State *L, const char *mt_name, const luaL_Reg *methods,
                                    const claw_lua_wait_adapter_t *wait_adapter);

/**
 * @brief Register a managed-handle metatable adding shared __gc, __close, and close methods
 */
void claw_lua_hw_register_handle_mt(lua_State *L, const char *mt_name, const luaL_Reg *methods,
                                    const claw_lua_wait_adapter_t *wait_adapter);

/**
 * @brief Read an optional integer field within [min, max] from a Lua options table
 */
lua_Integer claw_lua_hw_opt_int_field(lua_State *L, int table_idx, const char *name,
                                      lua_Integer default_val, lua_Integer min, lua_Integer max);

/**
 * @brief Match an optional string field against a NULL-terminated array of names
 */
int claw_lua_hw_opt_enum_field(lua_State *L, int table_idx, const char *name,
                               const char *const *names, int default_idx);

/**
 * @brief Read and validate a finite floating-point argument within [min, max]
 */
double claw_lua_hw_check_finite_range(lua_State *L, int idx, double min, double max, const char *what);

/**
 * @brief Pop or wait for an item from an event queue, pushing nil + "timeout" on timeout
 *
 * @return true when out_item is populated, false when timeout results were pushed
 */
bool claw_lua_hw_wait_event(lua_State *L, claw_lua_event_queue_handle_t queue, int timeout_idx, void *out_item);

/**
 * @brief Parse a Lua string or 0-255 byte array table (with max_table_len limit) into a byte buffer
 */
const uint8_t *claw_lua_hw_parse_bytes(lua_State *L, int idx, size_t max_table_len, size_t *out_len);

/**
 * @brief Lazily create and return a static mutex handle
 */
SemaphoreHandle_t claw_lua_hw_once_mutex(claw_lua_hw_once_mutex_t *once);

#ifdef __cplusplus
}
#endif
