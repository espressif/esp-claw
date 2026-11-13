#pragma once
#include "claw_lua_runtime.h"
// Application-owned runtime. Construct once during boot before registering modules.
esp_err_t app_lua_runtime_create(claw_hw_registry_handle_t registry, claw_lua_job_event_cb_t callback, void *ctx);
claw_lua_runtime_handle_t app_lua_runtime_get(void);
