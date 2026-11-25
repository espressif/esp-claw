/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Shared App lifecycle for Launcher, Lua package management and MCP development.
#pragma once
#include "app_registry.h"
#include "claw_lua_runtime.h"
#include "claw_lua_ipc.h"
typedef struct claw_app_service_t *claw_app_service_handle_t;
typedef struct {
    claw_lua_runtime_handle_t runtime;
} claw_app_service_config_t;
esp_err_t claw_app_service_create(const claw_app_service_config_t *config, claw_app_service_handle_t *out);
// Quiesce callers and drain Runtime before delete. Installed packages persist.
esp_err_t claw_app_service_delete(claw_app_service_handle_t handle);
// Returns a caller-owned JSON string; release with free().
esp_err_t claw_app_service_list(claw_app_service_handle_t handle, char **out_json);
esp_err_t claw_app_service_start(claw_app_service_handle_t handle, const char *app_id, const char *args_json,
                                 bool replace, const claw_execution_context_t *context, claw_lua_job_id_t out_id);
esp_err_t claw_app_service_publish(claw_app_service_handle_t handle, const char *app_id);
esp_err_t claw_app_service_install(claw_app_service_handle_t handle, const app_registry_install_config_t *config,
                                   app_registry_install_result_t *out);
esp_err_t claw_app_service_remove(claw_app_service_handle_t handle, const char *app_id, const char *expected_revision);

#define CLAW_APP_COMMAND_BYTES 1536
#define CLAW_APP_COMMAND_ID_SIZE 17
typedef char claw_app_command_id_t[CLAW_APP_COMMAND_ID_SIZE];
typedef struct {
    const char *instance; // Direct App sender, from Runtime.
    const char *rule; // Native ingress only, from the executing Router rule.
    const claw_execution_context_t *host;
} claw_app_command_source_t;
esp_err_t claw_app_service_send_command(claw_app_service_handle_t handle, const claw_app_command_source_t *source,
                                        const char *app_id, const char *command, const char *payload_json, claw_app_command_id_t reply_id);
esp_err_t claw_app_service_receive_command(claw_app_service_handle_t handle, claw_lua_ipc_handle_t endpoint,
                                           char *buffer, size_t capacity, size_t *length);
esp_err_t claw_app_service_reply(claw_app_service_handle_t handle, const char *instance, const char *id, const char *json);
esp_err_t claw_app_service_command_result(claw_app_service_handle_t handle, const claw_app_command_source_t *source,
                                          const char *id, char **out_json);
