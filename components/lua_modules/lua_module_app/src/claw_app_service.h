// Shared App lifecycle for Launcher, Lua package management and MCP development.
#pragma once
#include "app_registry.h"
#include "claw_lua_runtime.h"
typedef struct claw_app_service_t *claw_app_service_handle_t;
typedef struct { claw_lua_runtime_handle_t runtime; } claw_app_service_config_t;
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
