/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>

#include "app_config.h"
#include "claw_app_service.h"
#include "claw_service_ref.h"
#include "esp_err.h"
#include "skills_lab_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

// Store package manager bound to this application's App and skill roots.
typedef struct app_pkg_t *app_pkg_handle_t;

// Paths and the App service are borrowed and must outlive the package manager.
typedef struct {
    const char *server_url;
    const char *data_dir;  // Receipts and install journal
    const char *cache_dir; // Downloads, catalog pages and icons
    claw_app_service_handle_t apps;
    const char *apps_root;
    const char *system_apps_root;
    const char *skills_root;
    const char *system_skills_root;
    app_config_handle_t settings;            // Persists the store credential
    const skills_lab_settings_t *credential; // Credential saved before this boot; copied
} app_pkg_config_t;

/**
 * @brief Create the package manager and settle any install interrupted by a reset.
 *
 *        Touches only the filesystem, so it can run before the App registry and Agent are initialized.
 */
esp_err_t app_pkg_create(const app_pkg_config_t *config, app_pkg_handle_t *ret_handle);

// Reference bound to the "pkg" Lua module.
claw_service_ref_handle_t app_pkg_get_ref(app_pkg_handle_t handle);

// Replace the store credential after its settings changed; does not save it again.
esp_err_t app_pkg_apply_credential(app_pkg_handle_t handle, const skills_lab_settings_t *settings);

// Queue removal of a writable App and drop any matching store receipt.
esp_err_t app_pkg_remove_app(app_pkg_handle_t handle, const char *app_id);

// Cancel jobs, join the worker and drain reference borrowers; call before the Agent and App service stop.
esp_err_t app_pkg_stop(app_pkg_handle_t handle, uint32_t timeout_ms);

// Call after the Lua runtime is deleted; ESP_ERR_INVALID_STATE while a Lua watcher or lease remains.
esp_err_t app_pkg_delete(app_pkg_handle_t handle);

#ifdef __cplusplus
}
#endif
