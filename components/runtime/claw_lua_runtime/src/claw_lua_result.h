/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded result storage survives VM/job-history eviction, until TTL or shutdown.
#pragma once
#include "claw_lua_runtime.h"

typedef struct claw_lua_result_store_t *claw_lua_result_store_handle_t;
typedef struct claw_lua_result_sink_t *claw_lua_result_sink_handle_t;
esp_err_t claw_lua_result_store_create(const claw_lua_runtime_config_t *config, claw_lua_result_store_handle_t *out);
void claw_lua_result_store_delete(claw_lua_result_store_handle_t store);
esp_err_t claw_lua_result_sink_create(claw_lua_result_store_handle_t store, size_t inline_limit,
                                      const claw_execution_context_t *owner, claw_lua_result_sink_handle_t *out);
bool claw_lua_result_write(void *sink, const char *data, size_t length);
esp_err_t claw_lua_result_finish(claw_lua_result_sink_handle_t sink, char **value_json, char **reference_json);
void claw_lua_result_sink_delete(claw_lua_result_sink_handle_t sink);
bool claw_lua_result_path_owned(claw_lua_result_store_handle_t store, const char *path,
                                const claw_execution_context_t *owner);
