/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_im_gateway.h"
#include "claw_im_session.h"
#include "claw_lua_module.h"
// Borrowed services must outlive the runtime and its VMs.
esp_err_t lua_module_im_register(claw_lua_runtime_handle_t runtime, claw_im_gateway_handle_t gateway,
                                 claw_im_session_handle_t sessions);
