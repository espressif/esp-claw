/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"
esp_err_t lua_module_skill_register(claw_lua_runtime_handle_t runtime);
extern const claw_lua_module_desc_t lua_module_skill_desc;
