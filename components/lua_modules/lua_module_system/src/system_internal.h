/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "lua.h"
#include "lua_module_system.h"

#define SYSTEM_MODULE_NAME "system"
#define SYSTEM_WAIT_SLICE_MS 100
#define SYSTEM_MAC_TEXT_LEN 18

// Instance state shared by all VMs of one runtime; immutable after registration.
typedef struct {
    lua_module_system_config_t config;
} system_context_t;

system_context_t *system_context(lua_State *L);

// Set a counter field as an integer, or as a float when it exceeds the Lua integer range.
void system_set_count(lua_State *L, const char *field, uint64_t value);
void system_set_text(lua_State *L, const char *field, const char *value);
void system_set_bool(lua_State *L, const char *field, bool value);

void system_format_mac(const uint8_t mac[6], char text[SYSTEM_MAC_TEXT_LEN]);

// Sleep up to wait_ms in short slices; returns false when the job is cancelled.
bool system_sleep(lua_State *L, uint32_t wait_ms);

// Optional integer field of an options table at index; raises on a wrong type or range.
uint32_t system_opt_field(lua_State *L, int index, const char *field, uint32_t fallback, uint32_t max_value);

void system_add_info(lua_State *L);
void system_add_tasks(lua_State *L);
void system_add_net(lua_State *L);
void system_add_power(lua_State *L);
