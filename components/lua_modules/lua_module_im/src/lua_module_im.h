/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_im_gateway.h"
#include "claw_im_session.h"
#include "claw_lua_module.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register the "im" Lua module on a Lua runtime
 *
 * @note Borrowed gateway and sessions handles must outlive the runtime and all of its VMs.
 *
 * @param[in] runtime   Lua runtime handle
 * @param[in] gateway   Borrowed IM gateway handle
 * @param[in] sessions  Borrowed IM session manager handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  runtime, gateway, or sessions is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_im_register(claw_lua_runtime_handle_t runtime, claw_im_gateway_handle_t gateway,
                                 claw_im_session_handle_t sessions);

#ifdef __cplusplus
}
#endif
