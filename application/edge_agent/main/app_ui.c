/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_ui.h"
#include "sdkconfig.h"

#if CONFIG_APP_SYSTEM_UI_ENABLE
#include <string.h>
#include "esp_check.h"
#include "esp_log.h"
#include "system_ui.h"
#include "cJSON.h"
#include "system_ui_settings.h"
#define APP_UI_THEME_FIELD "theme_id"

static const char *TAG = "app_ui";
static bool s_open_setup_card_on_ap;

static bool action_is_lua_script(const char *action)
{
    if (!action || action[0] != '/' || strstr(action, "..")) {
        return false;
    }
    size_t len = strlen(action);
    return len > 4 && !strcmp(action + len - 4, ".lua");
}

static void launcher_select(const system_ui_launcher_item_t *selection, void *ctx)
{
    if (!selection || !action_is_lua_script(selection->action)) {
        ESP_LOGW(TAG, "invalid launcher action");
        return;
    }
    claw_app_service_handle_t apps = app_runtime_acquire_apps(ctx);
    if (!apps) {
        return;
    }
    claw_lua_job_id_t id;
    esp_err_t err = claw_app_service_start(apps, selection->id, selection->args_json, CLAW_APP_START_REUSE_OR_REPLACE,
                                           claw_app_service_desktop_context(), id);
    app_runtime_release(ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "launcher submission failed: app=%s err=%s", selection->id, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "launcher accepted job=%s app=%s", id, selection->id);
    }
}

static void launcher_remove(const system_ui_launcher_item_t *selection, void *ctx)
{
    if (!selection || !selection->id || !selection->id[0]) {
        ESP_LOGW(TAG, "invalid launcher remove request");
        return;
    }
    esp_err_t err = app_runtime_remove_app(ctx, selection->id);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "launcher remove failed: app=%s err=%s", selection->id, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "launcher remove requested: app=%s", selection->id);
    }
}

esp_err_t app_ui_theme_submit(void *ctx, const char *id, uint32_t *operation)
{
    if (!id || !ctx || !operation) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *patch = cJSON_CreateObject();
    if (!patch || !cJSON_AddStringToObject(patch, APP_UI_THEME_FIELD, id)) {
        cJSON_Delete(patch);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = app_config_submit(ctx, patch, operation, NULL);
    if (err != ESP_OK) {
        cJSON_Delete(patch);
    }
    return err;
}

bool app_ui_haptic_click(void)
{
    if (!system_ui_is_started()) {
        return false;
    }
    system_ui_click_feedback();
    return true;
}

static esp_err_t request_theme(const char *id, void *ctx)
{
    uint32_t operation;
    return app_ui_theme_submit(ctx, id, &operation);
}

static esp_err_t prepare_ui_settings(const void *next, const void *previous, void **tx, void *ctx)
{
    (void)previous;
    (void)ctx;
    system_ui_settings_change_handle_t change = NULL;
    esp_err_t err = system_ui_prepare_settings(next, &change);
    if (err == ESP_OK) {
        *tx = change;
    }
    return err;
}

static esp_err_t finish_ui_settings(void *tx, bool committed, const void *next, const void *previous, void *ctx)
{
    (void)next;
    (void)previous;
    (void)ctx;
    return system_ui_finish_settings(tx, committed);
}

static esp_err_t ui_settings_status(void *ctx)
{
    (void)ctx;
    return system_ui_home_theme_status();
}

static const app_config_ops_t ui_settings_ops = {
    .prepare = prepare_ui_settings,
    .finish = finish_ui_settings,
    .status = ui_settings_status,
};

#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
// Runs under the LVGL lock; shutdown quiesces the UI before the Agent host is released.
static esp_err_t get_agent_activity(system_ui_agent_activity_t *out, void *ctx)
{
    agent_host_handle_t agent = app_runtime_acquire_agent(ctx);
    if (!agent) {
        *out = (system_ui_agent_activity_t) {
            .phase = SYSTEM_UI_AGENT_NOT_READY
        };
        return ESP_OK;
    }
    agent_host_activity_t activity;
    esp_err_t err = agent_host_try_get_activity(agent, &activity);
    app_runtime_release(ctx);
    if (err != ESP_OK) {
        return err;
    }

    static const system_ui_agent_result_t results[] = {
        [AGENT_HOST_TURN_NONE] = SYSTEM_UI_AGENT_RESULT_NONE,
        [AGENT_HOST_TURN_SUCCEEDED] = SYSTEM_UI_AGENT_RESULT_SUCCEEDED,
        [AGENT_HOST_TURN_FAILED] = SYSTEM_UI_AGENT_RESULT_FAILED,
        [AGENT_HOST_TURN_CANCELLED] = SYSTEM_UI_AGENT_RESULT_CANCELLED,
        [AGENT_HOST_TURN_INTERRUPTED] = SYSTEM_UI_AGENT_RESULT_INTERRUPTED,
    };
    system_ui_agent_phase_t phase = SYSTEM_UI_AGENT_IDLE;
    if (activity.active_turns || activity.active_subagents) {
        phase = (activity.active_turns > activity.waiting_turns || activity.active_subagents)
                ? SYSTEM_UI_AGENT_WORKING : SYSTEM_UI_AGENT_WAITING;
    }
    *out = (system_ui_agent_activity_t) {
        .phase = phase,
        .last_result = results[activity.last_result],
        .completion_seq = activity.completion_seq,
        .completed_at_us = activity.completed_at_us,
        .active_subagents = activity.active_subagents,
    };
    return ESP_OK;
}
#endif

esp_err_t app_ui_start(app_runtime_handle_t runtime, app_config_handle_t settings)
{
    wifi_settings_t wifi_cfg;
    s_open_setup_card_on_ap = (app_config_read(settings, "wifi", &wifi_cfg, sizeof(wifi_cfg)) != ESP_OK ||
                               wifi_cfg.wifi_ssid[0] == '\0');
    system_ui_config_t ui = {
#if CONFIG_SYSTEM_UI_SCENE_SUPPORT
        .get_agent_activity = get_agent_activity,
        .agent_activity_ctx = runtime,
#endif
        .request_theme = request_theme,
        .theme_ctx = settings,
    };
    system_ui_settings_t config;
    ui.home_theme_read_error = app_config_read(settings, system_ui_settings_schema.id, &config, sizeof(config));
    if (ui.home_theme_read_error == ESP_OK) {
        // Let the loader report invalid IDs through the same status as missing packages.
        ui.home_theme_id = config.theme_id;
        ui.language = strcmp(config.ui_language, "zh-cn") == 0 ? SYSTEM_UI_LANGUAGE_ZH_CN : SYSTEM_UI_LANGUAGE_EN;
    } else {
        ESP_LOGW(TAG, "Unreadable UI settings; using default home: %s", esp_err_to_name(ui.home_theme_read_error));
    }
    ESP_RETURN_ON_ERROR(system_ui_start(&ui), TAG, "start system UI failed");
    ESP_RETURN_ON_ERROR(app_config_bind(settings, system_ui_settings_schema.id, &ui_settings_ops, NULL), TAG, "bind UI settings failed");
    const system_ui_callbacks_t callbacks = {
        .on_launcher_select = launcher_select,
        .on_launcher_remove = launcher_remove,
    };
    return system_ui_set_callbacks(&callbacks, runtime);
}

esp_err_t app_ui_set_network_status(wifi_manager_handle_t wifi, const wifi_manager_status_t *status)
{
    system_ui_network_state_t state = {
        .sta_connected = status->sta_connected,
        .sta_ssid = status->sta_ssid,
        .sta_ip = status->sta_ip,
        .ap_ssid = status->ap_active ? status->ap_ssid : NULL,
        .ap_ip = status->ap_ip,
    };
    wifi_manager_ap_credentials_t credentials;
    if (status->ap_active && !status->sta_connected && wifi_manager_get_ap_credentials(wifi, &credentials) == ESP_OK) {
        state.ap_ssid = credentials.ssid;
        state.ap_password = credentials.password;
    }
    esp_err_t err = system_ui_update_network(&state);
    // Open the setup QR card only once the SoftAP is ready so users never see a placeholder flash.
    if (err == ESP_OK && s_open_setup_card_on_ap && status->ap_active && !status->sta_connected) {
        s_open_setup_card_on_ap = false;
        (void)system_ui_set_network_card_open(true);
    } else if (status->sta_connected) {
        s_open_setup_card_on_ap = false;
    }
    return err;
}

void app_ui_reload_home(void)
{
    if (!system_ui_is_started()) {
        return;
    }
    esp_err_t err = system_ui_reload_home();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Reload UI after launcher change failed: %s", esp_err_to_name(err));
    }
}

#else

esp_err_t app_ui_start(app_runtime_handle_t runtime, app_config_handle_t settings)
{
    (void)runtime;
    (void)settings;
    return ESP_OK;
}

esp_err_t app_ui_set_network_status(wifi_manager_handle_t wifi, const wifi_manager_status_t *status)
{
    (void)wifi;
    (void)status;
    return ESP_OK;
}

void app_ui_reload_home(void)
{
}

#endif
