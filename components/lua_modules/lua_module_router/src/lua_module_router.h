/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
#include "claw_event_router.h"
// Borrowed service must outlive the runtime's jobs and module registration.
esp_err_t lua_module_router_register(claw_lua_runtime_handle_t runtime, claw_event_router_handle_t router);
// Bind ctx to the claw_event_router_handle_t.
extern const claw_lua_module_desc_t lua_module_router_desc;
