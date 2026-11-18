// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "claw_hw_registry.h"
#include "app_llm_settings.h"
#include "telegram_settings.h"
#include "qq_settings.h"
#include "feishu_settings.h"
#include "wechat_settings.h"
#include "web_search_settings.h"
#include "http_settings.h"
#include "scheduler_settings.h"
#include "time_sync_settings.h"
#include "mcp_server_settings.h"
#include "app_lua_settings.h"
#include "claw_app_service.h"
claw_app_service_handle_t app_claw_app_service_get(void);
#define APP_CLAW_STR_LEN 320
#define APP_CLAW_SHORT_STR_LEN 32
#define APP_CLAW_MODEL_LEN 64
#define APP_CLAW_TIMEOUT_LEN 16
#define APP_CLAW_PATH_LEN 64
#define APP_CLAW_FILE_PATH_LEN 96
// Startup assembly only. Runtime configuration is owned by each component.
typedef struct {
    app_llm_settings_t llm;
    telegram_settings_t telegram;
    qq_settings_t qq;
    feishu_settings_t feishu;
    wechat_settings_t wechat;
    web_search_settings_t search;
    http_settings_t http;
    scheduler_settings_t scheduler;
    time_sync_settings_t time_sync;
    mcp_server_settings_t mcp_server;
    app_lua_settings_t lua;
} app_claw_config_t;
typedef bool (*app_claw_network_ready_fn)(void *user_ctx);
esp_err_t app_claw_set_network_ready_callback(app_claw_network_ready_fn network_ready, void *user_ctx);
bool app_claw_is_running(void);
bool app_claw_acquire(void);
void app_claw_release(void);
esp_err_t app_claw_stop(uint32_t timeout_ms);
esp_err_t app_claw_start(const app_claw_config_t *config, claw_hw_registry_handle_t registry);
// Configuration-only dispatch. The caller serializes writes and owns rollback.
bool app_claw_component_active(const char *component);
esp_err_t app_claw_configure(const char *component, const void *config);
esp_err_t app_claw_ui_start(void);
esp_err_t app_claw_set_network_status(bool sta_connected, const char *ap_ssid);
