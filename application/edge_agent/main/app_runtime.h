/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Application composition root: owns the native services, the Agent and the Lua runtime.
#pragma once

#include <stdint.h>
#include "agent_host.h"
#include "app_config.h"
#include "claw_app_service.h"
#include "claw_hw_registry.h"
#include "claw_lua_runtime.h"
#include "claw_restart.h"
#include "http_server.h"
#include "wifi_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct app_runtime_t *app_runtime_handle_t;

typedef struct {
    app_config_handle_t settings;       // Borrowed; outlives the runtime
    claw_hw_registry_handle_t hardware; // Borrowed; outlives the runtime
    claw_restart_handle_t restart;      // Borrowed; outlives the runtime
    wifi_manager_handle_t wifi;         // Borrowed; outlives the runtime
} app_runtime_config_t;

/**
 * @brief Allocate the owner and bind its live configuration components
 *
 *        Bound components report "saved, not live" until app_runtime_start succeeds.
 */
esp_err_t app_runtime_create(const app_runtime_config_t *config, app_runtime_handle_t *ret_handle);

/**
 * @brief Start services once per boot and publish live configuration under a startup lease
 *
 *        A competing stop closes admission and waits for initialization to leave.
 *        Failure releases the startup lease before draining partially started services.
 */
esp_err_t app_runtime_start(app_runtime_handle_t handle);

/**
 * @brief Close admission and drain; settings stay available. A timeout retains owners for retry
 */
esp_err_t app_runtime_stop(app_runtime_handle_t handle, uint32_t timeout_ms);

// Lease used by the HTTP server for its runtime routes.
http_server_runtime_lease_t app_runtime_http_lease(app_runtime_handle_t handle);

// Non-NULL results hold a lease that must be returned with app_runtime_release().
claw_lua_runtime_handle_t app_runtime_acquire_lua(app_runtime_handle_t handle);
claw_app_service_handle_t app_runtime_acquire_apps(app_runtime_handle_t handle);
agent_host_handle_t app_runtime_acquire_agent(app_runtime_handle_t handle);
void app_runtime_release(app_runtime_handle_t handle);

// Rebase schedules after a wall-clock or timezone change; ESP_OK while stopped.
esp_err_t app_runtime_time_changed(app_runtime_handle_t handle);

// Refresh the Agent skill registry from disk; ESP_ERR_INVALID_STATE while the runtime is stopped.
esp_err_t app_runtime_reload_skills(app_runtime_handle_t handle);

// Remove a writable App; stops a desktop-owned running instance first when present.
esp_err_t app_runtime_remove_app(app_runtime_handle_t handle, const char *app_id);

#ifdef __cplusplus
}
#endif
