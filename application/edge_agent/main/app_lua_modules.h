/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "agent_host.h"
#include "app_config.h"
#include "claw_app_service.h"
#include "claw_event_router.h"
#include "claw_im_host.h"
#include "claw_lua_runtime.h"
#include "claw_restart.h"
#include "claw_service_ref.h"
#include "http_settings.h"
#include "image_gen_settings.h"
#include "llm_settings.h"
#include "mcp_mdns.h"
#include "web_search_settings.h"
#include "wifi_manager.h"

#ifdef __cplusplus
extern "C" {
#endif

// Live handles of the modules that accept settings updates.
typedef struct app_lua_modules_t *app_lua_modules_handle_t;

// Services and startup settings are borrowed; services must outlive the Lua runtime.
typedef struct {
    claw_lua_runtime_handle_t runtime;
    app_config_handle_t settings;
    wifi_manager_handle_t wifi;
    claw_app_service_handle_t apps;
    claw_restart_handle_t restart;
    agent_host_handle_t agent;
    struct audio_service *audio; // Borrowed audio admission owner; NULL when not compiled
    claw_event_router_handle_t router;
    claw_im_host_handle_t im;
    claw_service_ref_handle_t scheduler;  // NULL when not compiled in
    claw_service_ref_handle_t time_sync;  // NULL when not compiled in
    claw_service_ref_handle_t mcp_server; // NULL when not compiled in
    mcp_mdns_handle_t mcp_discovery;      // NULL when not compiled in
    claw_service_ref_handle_t pkg;        // NULL when not compiled in
    const llm_settings_t *llm;
    const image_gen_settings_t *image_gen;
    const web_search_settings_t *search;
    const http_settings_t *http;
} app_lua_modules_config_t;

/**
 * @brief Add builtin package paths, then install every module selected by Kconfig.
 */
esp_err_t app_lua_modules_install(const app_lua_modules_config_t *config, app_lua_modules_handle_t *ret_handle);

// ESP_ERR_NOT_SUPPORTED when the consuming module is not installed.
esp_err_t app_lua_modules_configure_llm(app_lua_modules_handle_t handle, const llm_settings_t *settings,
                                        const claw_agent_api_config_t *api);
esp_err_t app_lua_modules_configure_image_gen(app_lua_modules_handle_t handle, const image_gen_settings_t *settings);
esp_err_t app_lua_modules_configure_search(app_lua_modules_handle_t handle, const web_search_settings_t *settings);
esp_err_t app_lua_modules_configure_http(app_lua_modules_handle_t handle, const http_settings_t *settings);

// Call after the Lua runtime is deleted; the module handles belong to the runtime.
void app_lua_modules_delete(app_lua_modules_handle_t handle);

#ifdef __cplusplus
}
#endif
