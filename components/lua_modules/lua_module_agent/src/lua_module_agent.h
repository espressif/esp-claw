/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "agent_host.h"
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
// Borrowed service must outlive runtime and every VM.
esp_err_t lua_module_agent_register(claw_lua_runtime_handle_t runtime, agent_host_handle_t service);
// Bind ctx to the agent_host_handle_t.
extern const claw_lua_module_desc_t lua_module_agent_desc;
