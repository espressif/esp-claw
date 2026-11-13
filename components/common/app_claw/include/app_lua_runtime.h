#pragma once
#include "claw_lua_runtime.h"
// Application-owned runtime. Construct once during boot before registering modules.
esp_err_t app_lua_runtime_create(claw_hw_registry_handle_t registry, claw_lua_job_event_cb_t callback, void *ctx);
claw_lua_runtime_handle_t app_lua_runtime_get(void);
#include "app_claw.h"
#include "app_storage_paths.h"
esp_err_t app_lua_runtime_prepare(const app_claw_config_t *config, const app_claw_storage_paths_t *paths);

// Requires all VM jobs drained and the Rust Agent deinitialized.
esp_err_t app_lua_runtime_delete(void);
