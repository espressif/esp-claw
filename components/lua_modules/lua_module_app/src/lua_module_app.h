/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_module.h"
#include "claw_app_service.h"
#include "claw_lua_module_registry.h"
esp_err_t lua_module_app_register(claw_lua_runtime_handle_t runtime, claw_app_service_handle_t service);
// Bind ctx to the claw_app_service_handle_t.
extern const claw_lua_module_desc_t lua_module_app_desc;
