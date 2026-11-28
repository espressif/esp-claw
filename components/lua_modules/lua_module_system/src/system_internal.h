/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_service_ref.h"
#pragma once
#include "lua_module_system.h"
#include "claw_time_sync.h"
void lua_system_push_uint(lua_State *L, uint64_t value);
void lua_system_add_details(lua_State *L, int table, int sections);
#define SYSTEM_TASK_SNAPSHOT_MAX 512
#define SYSTEM_TASK_SNAPSHOT_RESERVE 4
void lua_system_add_services(lua_State *L);
esp_err_t lua_system_register(claw_lua_runtime_handle_t runtime, const lua_module_system_config_t *config);
