/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_hw_registry.h"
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
 * @param[in]     owner  Owner label recorded in the registry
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
 *        Resets lease->id to CLAW_HW_CLAIM_INVALID on success.
 *
 * @param[in,out] lease  Hardware lease to release; empty lease is a no-op
 *
 * @return
 *       - ESP_OK  On success, or lease is already empty
 *       - Others  Error from claw_hw_registry_release()
 */
esp_err_t claw_lua_hw_release(claw_lua_hw_lease_t *lease);

/**
 * @brief Claim a single GPIO pin through the VM's hardware registry
 *
 * @param[in]     L      Lua state of a managed VM
 * @param[in,out] lease  Empty lease populated on success
 * @param[in]     owner  Owner label recorded in the registry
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

#ifdef __cplusplus
}
#endif
