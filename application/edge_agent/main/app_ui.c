/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_ui.h"
#include "sdkconfig.h"

#if CONFIG_APP_SYSTEM_UI_ENABLE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_check.h"
#include "esp_log.h"
#include "system_ui.h"

static const char *TAG = "app_ui";
static const claw_execution_context_t s_launcher_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "launcher"};

static bool job_value_is_empty(const char *value)
{
    return !value || !value[0] || !strcmp(value, "(unnamed)") || !strcmp(value, "none");
}

static void set_job_title(system_ui_task_item_t *item, const char *path, const char *name, const char *job_id)
{
    const char *title = NULL;
    if (!job_value_is_empty(path)) {
        const char *slash = strrchr(path, '/');
        title = slash ? slash + 1 : path;
    }
    if (job_value_is_empty(title) && !job_value_is_empty(name)) {
        title = name;
    }
    if (job_value_is_empty(title)) {
        title = job_id ? job_id : "";
    }
    size_t len = strlen(title);
    if (len > 4 && !strcmp(title + len - 4, ".lua")) {
        len -= 4;
    }
    snprintf(item->title, sizeof(item->title), "%.*s", (int)len, title);
}

static const char *job_string(const cJSON *item, const char *name)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, name));
    return text ? text : "";
}

static size_t jobs_provider(system_ui_task_item_t *out, size_t max, void *ctx)
{
    claw_lua_runtime_handle_t lua = out && max ? app_runtime_acquire_lua(ctx) : NULL;
    if (!lua) {
        return 0;
    }
    char *json = NULL;
    esp_err_t err = claw_lua_runtime_list(lua, &s_launcher_context, &json);
    app_runtime_release(ctx);
    if (err != ESP_OK) {
        return 0;
    }
    cJSON *jobs = cJSON_Parse(json);
    free(json);
    size_t count = 0;
    const cJSON *job;
    cJSON_ArrayForEach(job, jobs) {
        const char *status = job_string(job, "status");
        if (strcmp(status, "queued") && strcmp(status, "running") && strcmp(status, "stopping")) {
            continue;
        }
        if (count == max) {
            break;
        }
        const char *id = job_string(job, "job_id");
        strlcpy(out[count].id, id, sizeof(out[count].id));
        set_job_title(&out[count], job_string(job, "path"), job_string(job, "name"), id);
        strlcpy(out[count].status, status, sizeof(out[count].status));
        const cJSON *elapsed = cJSON_GetObjectItemCaseSensitive(job, "elapsed_ms");
        snprintf(out[count].detail, sizeof(out[count].detail), "%.1fs %s", cJSON_GetNumberValue(elapsed) / 1000.0,
                 job_string(job, "exclusive"));
        ++count;
    }
    cJSON_Delete(jobs);
    return count;
}

static esp_err_t cancel_jobs(app_runtime_handle_t runtime, const char *job_id)
{
    claw_lua_runtime_handle_t lua = app_runtime_acquire_lua(runtime);
    if (!lua) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = job_id ? claw_lua_runtime_cancel(lua, job_id, &s_launcher_context)
                    : claw_lua_runtime_cancel_all(lua, NULL, &s_launcher_context);
    app_runtime_release(runtime);
    if (err == ESP_OK) {
        (void)system_ui_refresh_tasks();
    }
    return err;
}

static esp_err_t stop_job(const char *job_id, void *ctx)
{
    return job_id ? cancel_jobs(ctx, job_id) : ESP_ERR_INVALID_ARG;
}

static esp_err_t stop_all_jobs(void *ctx)
{
    return cancel_jobs(ctx, NULL);
}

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
    esp_err_t err = claw_app_service_start(apps, selection->id, selection->args_json, true, &s_launcher_context, id);
    app_runtime_release(ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "launcher submission failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "launcher accepted job=%s action=%s", id, selection->action);
    }
}

#if CONFIG_SYSTEM_UI_HOME_LOBSTER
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
    if (activity.active_turns) {
        phase = activity.active_turns > activity.waiting_turns ? SYSTEM_UI_AGENT_WORKING : SYSTEM_UI_AGENT_WAITING;
    }
    *out = (system_ui_agent_activity_t) {
        .phase = phase,
        .last_result = results[activity.last_result],
        .completion_seq = activity.completion_seq,
        .completed_at_us = activity.completed_at_us,
    };
    return ESP_OK;
}
#endif

esp_err_t app_ui_start(app_runtime_handle_t runtime)
{
#if CONFIG_SYSTEM_UI_HOME_LOBSTER
    const system_ui_config_t ui = {.get_agent_activity = get_agent_activity, .agent_activity_ctx = runtime};
    ESP_RETURN_ON_ERROR(system_ui_start(&ui), TAG, "start system UI failed");
#else
    ESP_RETURN_ON_ERROR(system_ui_start(NULL), TAG, "start system UI failed");
#endif
    const system_ui_callbacks_t callbacks = {
        .on_launcher_select = launcher_select,
        .get_tasks = jobs_provider,
        .on_stop_task = stop_job,
        .on_stop_all_tasks = stop_all_jobs,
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
#if CONFIG_SYSTEM_UI_HOME_LOBSTER
    wifi_manager_ap_credentials_t credentials;
    if (status->ap_active && !status->sta_connected && wifi_manager_get_ap_credentials(wifi, &credentials) == ESP_OK) {
        state.ap_ssid = credentials.ssid;
        state.ap_password = credentials.password;
    }
#endif
    return system_ui_update_network(&state);
}

void app_ui_refresh_tasks(void)
{
    (void)system_ui_refresh_tasks();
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

esp_err_t app_ui_start(app_runtime_handle_t runtime)
{
    (void)runtime;
    return ESP_OK;
}

esp_err_t app_ui_set_network_status(wifi_manager_handle_t wifi, const wifi_manager_status_t *status)
{
    (void)wifi;
    (void)status;
    return ESP_OK;
}

void app_ui_refresh_tasks(void)
{
}

void app_ui_reload_home(void)
{
}

#endif
