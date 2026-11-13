/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_im_gateway.h"
#include "app_im_session.h"
#include "app_claw.h"
#include "audio_hub.h"
#if CONFIG_APP_CLAW_LUA_RUNTIME
#include "app_registry.h"
#endif
#include "app_claw_cli.h"
#include "app_lua_modules.h"
#include "app_service_config.h"
#include "app_lifecycle.h"
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
#include "system_ui.h"
#endif

#include <stdbool.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "app_scheduler.h"
#include "app_mcp.h"
#include "app_time_sync.h"
#include "claw_agent.h"
#include "app_agent_service.h"
#include "claw_im_gateway.h"
#include "claw_im_session.h"
#include "claw_im_catalog.h"
#include "claw_paths.h"
#include "claw_skill.h"
#if CONFIG_APP_CLAW_EVENT_ROUTER
#include "app_event_router.h"
#include "claw_event_router.h"
#endif
#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#if CONFIG_APP_CLAW_LUA_RUNTIME
#include "app_lua_runtime.h"
#include "cJSON.h"
#endif

static const char *TAG = "app_claw";
#if CONFIG_APP_CLAW_EVENT_ROUTER
static const char *APP_STARTUP_EVENT_SOURCE = "app_claw";
static const char *APP_STARTUP_EVENT_TYPE = "startup";
static const char *APP_STARTUP_EVENT_KEY = "boot_completed";

static void app_claw_delivery(const claw_event_t *event, const claw_event_router_result_t *result, void *ctx)
{
    (void)ctx;
    if (strcmp(event->source, "agent") || strcmp(event->event_type, "out_message") || !event->session_id)
        return;
    // A successful arbitrary Lua action proves processing, not an IM send.
    bool processed = result->last_error == ESP_OK && result->action_count && result->route != CLAW_EVENT_ROUTER_DROPPED;
    if (!processed && event->request_id)
        (void)claw_im_session_clear_input_request(app_im_session_get(), event->session_id, event->request_id);
    esp_err_t err =
        claw_im_catalog_set_delivery(app_im_catalog_get(), event->session_id, processed ? "processed" : "failed");
    if (err != ESP_OK)
        ESP_LOGW(TAG, "Cannot save delivery status: %s", esp_err_to_name(err));
}

static esp_err_t app_claw_handle_im_gateway_inbound(const claw_im_gateway_inbound_event_t *inbound, void *user_ctx)
{
    claw_event_t event = {0};
    const char *event_type;

    (void)user_ctx;
    if (!inbound) {
        return ESP_ERR_INVALID_ARG;
    }

    event_type = inbound->event_type && inbound->event_type[0] ? inbound->event_type : "message";
    if (strcmp(event_type, "message") == 0 && inbound->text && inbound->text[0]) {
        return claw_im_session_publish_message(app_im_session_get(), inbound->source, inbound->channel,
                                               inbound->chat_id, CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT,
                                               inbound->text, inbound->sender_id, inbound->message_id);
    }

    strlcpy(event.source, inbound->source, sizeof(event.source));
    strlcpy(event.event_type, event_type, sizeof(event.event_type));
    strlcpy(event.source_channel, inbound->channel, sizeof(event.source_channel));
    strlcpy(event.chat_id, inbound->chat_id, sizeof(event.chat_id));
    if (inbound->sender_id) {
        strlcpy(event.sender_id, inbound->sender_id, sizeof(event.sender_id));
    }
    strlcpy(event.message_id, inbound->message_id, sizeof(event.message_id));
    if (inbound->content_type) {
        strlcpy(event.content_type, inbound->content_type, sizeof(event.content_type));
    }
    event.timestamp_ms = inbound->timestamp_ms > 0 ? inbound->timestamp_ms : esp_timer_get_time() / 1000;
    event.session_policy = CLAW_SESSION_POLICY_CHAT;
    snprintf(event.event_id, sizeof(event.event_id), "im-%lld", (long long)event.timestamp_ms);
    event.text = (char *)(inbound->text ? inbound->text : "");
    event.payload_json = (char *)(inbound->payload_json ? inbound->payload_json : "{}");
    return app_event_router_publish(&event);
}
#endif

#if CONFIG_APP_CLAW_LUA_RUNTIME
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
static const claw_execution_context_t s_launcher_context = {.source = CLAW_EXECUTION_SERVICE, .principal = "launcher"};
#endif
static void app_claw_lua_job_event_cb(const char *job_id, claw_lua_job_status_t status, void *user_ctx)
{
    (void)job_id;
    (void)status;
    (void)user_ctx;
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
    (void)system_ui_refresh_tasks();
#endif
}
#endif

#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE && CONFIG_APP_CLAW_LUA_RUNTIME
static bool app_claw_job_value_is_empty(const char *value)
{
    return !value || !value[0] || strcmp(value, "(unnamed)") == 0 || strcmp(value, "none") == 0;
}

static void app_claw_set_job_title(system_ui_task_item_t *item, const char *path, const char *name, const char *job_id)
{
    const char *title = NULL;
    const char *slash = NULL;
    size_t len = 0;

    if (!item) {
        return;
    }

    if (!app_claw_job_value_is_empty(path)) {
        slash = strrchr(path, '/');
        title = slash ? slash + 1 : path;
    }
    if (app_claw_job_value_is_empty(title) && !app_claw_job_value_is_empty(name)) {
        title = name;
    }
    if (app_claw_job_value_is_empty(title)) {
        title = job_id ? job_id : "";
    }

    len = strlen(title);
    if (len > 4 && strcmp(title + len - 4, ".lua") == 0) {
        len -= 4;
    }
    snprintf(item->title, sizeof(item->title), "%.*s", (int)len, title);
}

static const char *app_claw_job_string(const cJSON *item, const char *name)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, name));
    return text ? text : "";
}

static size_t app_claw_lua_jobs_provider(system_ui_task_item_t *out, size_t max, void *user_ctx)
{
    (void)user_ctx;
    if (!out || !max || !app_claw_acquire())
        return 0;
    char *json = NULL;
    if (claw_lua_runtime_list(app_lua_runtime_get(), &s_launcher_context, &json) != ESP_OK) {
        app_claw_release();
        return 0;
    }
    cJSON *jobs = cJSON_Parse(json);
    free(json);
    size_t count = 0;
    const cJSON *job;
    cJSON_ArrayForEach(job, jobs)
    {
        const char *status = app_claw_job_string(job, "status");
        if (strcmp(status, "queued") && strcmp(status, "running") && strcmp(status, "stopping"))
            continue;
        if (count == max)
            break;
        const char *id = app_claw_job_string(job, "job_id");
        strlcpy(out[count].id, id, sizeof(out[count].id));
        app_claw_set_job_title(&out[count], app_claw_job_string(job, "path"), app_claw_job_string(job, "name"), id);
        strlcpy(out[count].status, status, sizeof(out[count].status));
        const cJSON *elapsed = cJSON_GetObjectItemCaseSensitive(job, "elapsed_ms");
        snprintf(out[count].detail, sizeof(out[count].detail), "%.1fs %s", cJSON_GetNumberValue(elapsed) / 1000.0,
                 app_claw_job_string(job, "exclusive"));
        ++count;
    }
    cJSON_Delete(jobs);
    app_claw_release();
    return count;
}

static esp_err_t app_claw_lua_job_stop_cb(const char *job_id, void *user_ctx)
{
    (void)user_ctx;
    if (!app_claw_acquire())
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = claw_lua_runtime_cancel(app_lua_runtime_get(), job_id, &s_launcher_context);
    if (err == ESP_OK)
        (void)system_ui_refresh_tasks();
    app_claw_release();
    return err;
}

static esp_err_t app_claw_lua_jobs_stop_all_cb(void *user_ctx)
{
    (void)user_ctx;
    if (!app_claw_acquire())
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = claw_lua_runtime_cancel_all(app_lua_runtime_get(), NULL, &s_launcher_context);
    if (err == ESP_OK)
        (void)system_ui_refresh_tasks();
    app_claw_release();
    return err;
}

static bool app_claw_app_action_is_lua_script(const char *action)
{
    size_t len;

    if (action == NULL || action[0] != '/' || strstr(action, "..") != NULL) {
        return false;
    }
    len = strlen(action);
    return len > 4 && strcmp(action + len - 4, ".lua") == 0;
}

static void app_claw_app_select_cb(const system_ui_launcher_item_t *selection, void *user_ctx)
{
    (void)user_ctx;
    if (!selection || !app_claw_app_action_is_lua_script(selection->action)) {
        ESP_LOGW(TAG, "invalid launcher action");
        return;
    }
    if (!app_claw_acquire())
        return;
    claw_lua_request_t request = {
        .path = selection->action,
        .args_json = selection->args_json,
        .name = selection->id,
        .exclusive = "display",
        .replace = true,
        .timeout_set = true,
        .timeout_ms = 0,
    };
    claw_lua_job_id_t id;
    // Wait briefly for the previous App to release display hardware before retrying.
    const int64_t deadline = esp_timer_get_time() + 500000;
    esp_err_t err;
    do {
        err = claw_lua_runtime_submit(app_lua_runtime_get(), &request, &s_launcher_context, id);
        if (err != CLAW_LUA_ERR_BUSY)
            break;
        vTaskDelay(pdMS_TO_TICKS(20));
    } while (esp_timer_get_time() < deadline);
    if (err != ESP_OK)
        ESP_LOGE(TAG, "launcher submission failed: %s", esp_err_to_name(err));
    else
        ESP_LOGI(TAG, "launcher accepted job=%s action=%s", id, selection->action);
    app_claw_release();
}

#endif

typedef struct {
    app_lifecycle_handle_t lifecycle;
    app_claw_storage_paths_t paths;
    bool start_attempted, agent_initialized, audio_owned;
    SemaphoreHandle_t config_lock, updates;
    app_claw_config_t config;
    bool config_valid;
    atomic_bool running, stopping;
    app_claw_save_config_fn save_config;
    void *save_config_ctx;
    app_claw_network_ready_fn network_ready;
    void *network_ready_ctx;
    claw_scheduler_handle_t scheduler;
    claw_time_sync_handle_t time_sync;
} app_claw_state_t;
static _Atomic(app_claw_state_t *) s_app;
static esp_err_t app_claw_drain(void *ctx, int64_t deadline_us);

bool app_claw_is_running(void)
{
    app_claw_state_t *app = atomic_load(&s_app);
    return app && atomic_load(&app->running);
}

bool app_claw_acquire(void)
{
    app_claw_state_t *app = atomic_load(&s_app);
    return app && app_lifecycle_acquire(app->lifecycle);
}
void app_claw_release(void)
{
    app_claw_state_t *app = atomic_load(&s_app);
    if (app)
        app_lifecycle_release(app->lifecycle);
}
esp_err_t app_claw_stop(uint32_t timeout_ms)
{
    app_claw_state_t *app = atomic_load(&s_app);
    if (!app)
        return ESP_OK;
    atomic_store(&app->running, false);
    atomic_store(&app->stopping, true);
#if CONFIG_APP_CLAW_ENABLE_CLI
    app_claw_cli_request_stop();
#endif
    return app_lifecycle_stop(app->lifecycle, timeout_ms);
}

static void app_claw_audio_start_service(void)
{
    static const audio_hub_config_t config = {
        .mixer =
            {
                .sample_rate = 16000,
                .channels = 1,
                .bits = 16,
                .frame_ms = 20,
                .system_full_gain = 1.0f,
                .app_full_gain = 1.0f,
                .app_ducked_gain = 0.3f,
                .duck_release_ms = 300,
                .output_volume = 80,
            },
        .capture =
            {
                .sample_rate = 16000,
                .channels = 1,
                .bits = 16,
                .frame_ms = 20,
                .ring_frames = 8,
            },
    };
    esp_err_t err = audio_hub_start(&config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "audio_hub_start skipped: %s", esp_err_to_name(err));
    }
}

static esp_err_t app_claw_ensure_directory(const char *path)
{
    struct stat st = {0};

    if (stat(path, &st) == 0) {
        return S_ISDIR(st.st_mode) ? ESP_OK : ESP_FAIL;
    }
    return mkdir(path, 0755) == 0 ? ESP_OK : ESP_FAIL;
}

static esp_err_t app_claw_ensure_config_lock(void)
{
    if (atomic_load(&s_app))
        return ESP_OK;
    app_claw_state_t *candidate = calloc(1, sizeof(*candidate));
    if (!candidate)
        return ESP_ERR_NO_MEM;
    candidate->config_lock = xSemaphoreCreateMutex();
    candidate->updates = xSemaphoreCreateMutex();
    atomic_init(&candidate->running, false);
    atomic_init(&candidate->stopping, false);
    esp_err_t lifecycle_err = app_lifecycle_create(&(app_lifecycle_config_t){.drain = app_claw_drain, .ctx = candidate},
                                                   &candidate->lifecycle);
    bool ready = candidate->config_lock && candidate->updates && lifecycle_err == ESP_OK;
    app_claw_state_t *expected = NULL;
    if (ready && atomic_compare_exchange_strong(&s_app, &expected, candidate))
        return ESP_OK;
    if (candidate->config_lock)
        vSemaphoreDelete(candidate->config_lock);
    if (candidate->updates)
        vSemaphoreDelete(candidate->updates);
    (void)app_lifecycle_delete(candidate->lifecycle);
    free(candidate);
    return ready ? ESP_OK : ESP_ERR_NO_MEM;
}

static esp_err_t app_claw_store_current_config(const app_claw_config_t *config)
{
    ESP_RETURN_ON_FALSE(config, ESP_ERR_INVALID_ARG, TAG, "config is NULL");
    ESP_RETURN_ON_ERROR(app_claw_ensure_config_lock(), TAG, "config lock unavailable");

    xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
    s_app->config = *config;
    s_app->config_valid = true;
    xSemaphoreGive(s_app->config_lock);
    return ESP_OK;
}

esp_err_t app_claw_set_save_config_callback(app_claw_save_config_fn save_config, void *user_ctx)
{
    ESP_RETURN_ON_ERROR(app_claw_ensure_config_lock(), TAG, "config lock unavailable");

    xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
    s_app->save_config = save_config;
    s_app->save_config_ctx = user_ctx;
    xSemaphoreGive(s_app->config_lock);
    return ESP_OK;
}

esp_err_t app_claw_set_network_ready_callback(app_claw_network_ready_fn network_ready, void *user_ctx)
{
    ESP_RETURN_ON_ERROR(app_claw_ensure_config_lock(), TAG, "config lock unavailable");

    xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
    s_app->network_ready = network_ready;
    s_app->network_ready_ctx = user_ctx;
    xSemaphoreGive(s_app->config_lock);
    return ESP_OK;
}

esp_err_t app_claw_get_config(app_claw_config_t *out_config)
{
    ESP_RETURN_ON_FALSE(out_config, ESP_ERR_INVALID_ARG, TAG, "out_config is NULL");
    ESP_RETURN_ON_ERROR(app_claw_ensure_config_lock(), TAG, "config lock unavailable");

    xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
    if (!s_app->config_valid) {
        xSemaphoreGive(s_app->config_lock);
        return ESP_ERR_INVALID_STATE;
    }
    *out_config = s_app->config;
    xSemaphoreGive(s_app->config_lock);
    return ESP_OK;
}

esp_err_t app_claw_ui_start(void)
{
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
    ESP_RETURN_ON_ERROR(system_ui_start(NULL), TAG, "start system UI failed");
#if CONFIG_APP_CLAW_LUA_RUNTIME
    const system_ui_callbacks_t callbacks = {
        .on_launcher_select = app_claw_app_select_cb,
        .get_tasks = app_claw_lua_jobs_provider,
        .on_stop_task = app_claw_lua_job_stop_cb,
        .on_stop_all_tasks = app_claw_lua_jobs_stop_all_cb,
    };
    ESP_RETURN_ON_ERROR(system_ui_set_callbacks(&callbacks, NULL), TAG, "set system UI callbacks failed");
#endif
    return ESP_OK;
#else
    return ESP_OK;
#endif
}

esp_err_t app_claw_set_network_status(bool sta_connected, const char *ap_ssid)
{
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
    const system_ui_network_state_t state = {
        .sta_connected = sta_connected,
        .ap_ssid = ap_ssid,
    };
    return system_ui_update_network(&state);
#else
    (void)sta_connected;
    (void)ap_ssid;
    return ESP_OK;
#endif
}

#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE && CONFIG_APP_CLAW_LUA_RUNTIME
static void app_claw_registry_changed_cb(void *user_ctx)
{
    (void)user_ctx;
    if (!system_ui_is_started()) {
        return;
    }
    esp_err_t err = system_ui_reload_home();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Reload UI after launcher change failed: %s", esp_err_to_name(err));
    }
}
#endif

#if CONFIG_APP_CLAW_LUA_RUNTIME
static esp_err_t init_apps(const app_claw_storage_paths_t *paths)
{
    ESP_RETURN_ON_ERROR(app_registry_init(), TAG, "Failed to init App registry");
    ESP_RETURN_ON_ERROR(app_registry_add_directory(paths->apps_root_dir), TAG, "Failed to add writable App directory");
    ESP_RETURN_ON_ERROR(app_registry_add_directory(paths->system_apps_root_dir), TAG,
                        "Failed to add system App directory");
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
    ESP_RETURN_ON_ERROR(app_registry_register_changed_cb(app_claw_registry_changed_cb, NULL), TAG,
                        "Failed to register App listener");
#endif
    return app_registry_reload();
}
#endif

#if CONFIG_APP_CLAW_EVENT_ROUTER
static esp_err_t app_claw_publish_startup_event(void)
{
    static const char *payload_json = "{\"phase\":\"boot_completed\"}";

    ESP_LOGI(TAG, "Publishing startup trigger event: %s/%s", APP_STARTUP_EVENT_TYPE, APP_STARTUP_EVENT_KEY);
    return app_event_router_publish_trigger(APP_STARTUP_EVENT_SOURCE, APP_STARTUP_EVENT_TYPE, APP_STARTUP_EVENT_KEY,
                                            payload_json);
}
#endif

#if CONFIG_APP_CLAW_SCHEDULER && CONFIG_APP_CLAW_TIME_SYNC
static void app_time_sync_success(bool had_valid_time, void *ctx)
{
    (void)ctx;
    (void)had_valid_time;
    esp_err_t err = claw_scheduler_handle_time_sync(app_scheduler_get());
    if (err != ESP_OK)
        ESP_LOGW(TAG, "Scheduler time rebase failed: %s", esp_err_to_name(err));
}
#endif

// Resolve application service storage paths from the
// logical homes registered in claw_paths. This is where app_claw owns the data
// layout (the subdirectory convention); main only decides the mount points.
static esp_err_t build_storage_paths(app_claw_storage_paths_t *paths)
{
    memset(paths, 0, sizeof(*paths));

    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, NULL, paths->fatfs_base_path, sizeof(paths->fatfs_base_path)),
                        TAG, "data home unavailable");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "agent", paths->agent_root_dir, sizeof(paths->agent_root_dir)),
                        TAG, "agent root path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "agent/skill_state", paths->skill_state_root_dir,
                                        sizeof(paths->skill_state_root_dir)),
                        TAG, "skill state root path too long");
    ESP_RETURN_ON_ERROR(
        claw_paths_join(CLAW_PATH_DATA, "skills", paths->skills_root_dir, sizeof(paths->skills_root_dir)), TAG,
        "skills root path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "apps", paths->apps_root_dir, sizeof(paths->apps_root_dir)),
                        TAG, "App root path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "scripts", paths->lua_root_dir, sizeof(paths->lua_root_dir)),
                        TAG, "lua root path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "router_rules/router_rules.json", paths->router_rules_path,
                                        sizeof(paths->router_rules_path)),
                        TAG, "router rules path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_SYSTEM, ".recovery/router_rules/router_rules.json",
                                        paths->router_recovery_path, sizeof(paths->router_recovery_path)),
                        TAG, "router recovery path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "scheduler/schedules.json", paths->scheduler_rules_path,
                                        sizeof(paths->scheduler_rules_path)),
                        TAG, "scheduler rules path too long");
    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_SYSTEM, ".recovery/scheduler/schedules.json",
                                        paths->scheduler_recovery_path, sizeof(paths->scheduler_recovery_path)),
                        TAG, "scheduler recovery path too long");
    ESP_RETURN_ON_ERROR(
        claw_paths_join(CLAW_PATH_DATA, "inbox", paths->im_attachment_root, sizeof(paths->im_attachment_root)), TAG,
        "inbox path too long");

    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_SYSTEM, "skills", paths->system_skills_root_dir,
                                        sizeof(paths->system_skills_root_dir)),
                        TAG, "system skills root path too long");
    ESP_RETURN_ON_ERROR(
        claw_paths_join(CLAW_PATH_SYSTEM, "apps", paths->system_apps_root_dir, sizeof(paths->system_apps_root_dir)),
        TAG, "system App root path too long");

    ESP_RETURN_ON_ERROR(claw_paths_join(CLAW_PATH_DATA, "agent/ui_sessions.json", paths->im_catalog_path,
                                        sizeof(paths->im_catalog_path)),
                        TAG, "IM catalog path too long");
    return ESP_OK;
}

static void app_claw_fill_api_config(const app_claw_config_t *config, claw_agent_api_config_t *api)
{
    *api = (claw_agent_api_config_t){
        .api_key = config->llm_api_key,
        .backend_type = config->llm_backend_type,
        .model = config->llm_model,
        .base_url = config->llm_base_url,
        .auth_type = config->llm_auth_type,
        .max_tokens_field = config->llm_max_tokens_field,
        .reasoning_effort = config->llm_reasoning_effort,
        .timeout_ms = strtoul(config->llm_timeout_ms, NULL, 10),
        .max_tokens = strtoul(config->llm_max_tokens, NULL, 10),
        .image_max_bytes = strtoul(config->llm_default_image_max_bytes, NULL, 10),
        .image_remote_url_only = strcmp(config->llm_image_remote_url_only, "true") == 0,
    };
}

static esp_err_t app_claw_validate_endpoint(const app_claw_config_t *config)
{
    if (config->llm_endpoint_provider[0] && strcmp(config->llm_endpoint_provider, "static") != 0) {
        ESP_LOGE(TAG, "Rust runtime does not support endpoint provider: %s", config->llm_endpoint_provider);
        return ESP_ERR_NOT_SUPPORTED;
    }
    return ESP_OK;
}

claw_scheduler_handle_t app_scheduler_get(void)
{
    return s_app ? s_app->scheduler : NULL;
}
#if CONFIG_APP_CLAW_SCHEDULER
static esp_err_t app_scheduler_publish(const claw_event_t *event, void *ctx)
{
    (void)ctx;
    return app_event_router_publish(event);
}
#endif

claw_time_sync_handle_t app_time_sync_get(void)
{
    return s_app ? s_app->time_sync : NULL;
}

static esp_err_t app_claw_start_inner(const app_claw_config_t *config, claw_hw_registry_handle_t registry)
{
    app_claw_storage_paths_t *paths = &s_app->paths;
    claw_agent_config_t agent_config = {0};
#if CONFIG_APP_CLAW_EVENT_ROUTER
    claw_event_router_config_t router_config = {.on_result = app_claw_delivery};
#endif
    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(app_service_config_validate(config), TAG, "Invalid native service settings");
    ESP_RETURN_ON_ERROR(app_claw_store_current_config(config), TAG, "Failed to store Claw config");
    ESP_RETURN_ON_ERROR(build_storage_paths(paths), TAG, "Failed to resolve storage paths");
    ESP_RETURN_ON_ERROR(app_claw_ensure_directory(paths->agent_root_dir), TAG, "Failed to create agent root");
    ESP_RETURN_ON_ERROR(app_claw_ensure_directory(paths->skills_root_dir), TAG, "Failed to create skills root");
    ESP_RETURN_ON_ERROR(app_claw_ensure_directory(paths->skill_state_root_dir), TAG,
                        "Failed to create skill state root");

    ESP_RETURN_ON_FALSE(registry != NULL, ESP_ERR_INVALID_ARG, TAG, "hardware registry is required");
#if CONFIG_APP_CLAW_LUA_RUNTIME
    ESP_RETURN_ON_ERROR(app_lua_runtime_create(registry, app_claw_lua_job_event_cb, NULL), TAG,
                        "create Lua runtime failed");
    ESP_RETURN_ON_ERROR(app_mcp_create(app_lua_runtime_get(), !strcmp(config->mcp_server_enabled, "true")), TAG,
                        "create MCP services failed");
#endif
#if CONFIG_APP_CLAW_TIME_SYNC
    if (!strcmp(config->time_sync_enabled, "true"))
        ESP_RETURN_ON_ERROR(claw_time_sync_create(
                                &(claw_time_sync_config_t){
                                    .network_ready = s_app->network_ready,
                                    .network_ready_ctx = s_app->network_ready_ctx,
#if CONFIG_APP_CLAW_SCHEDULER
                                    .on_sync_success = app_time_sync_success,
#else
                                    .on_sync_success = NULL,
#endif
                                },
                                &s_app->time_sync),
                            TAG, "Create time synchronization service");
#endif
    ESP_RETURN_ON_ERROR(app_agent_service_create(&(app_agent_service_config_t){
#if CONFIG_APP_CLAW_ENABLE_CLI
                            .observer = app_claw_cli_observe,
#endif
                        }),
                        TAG, "Create Agent session service");
    ESP_RETURN_ON_ERROR(app_im_session_create(app_agent_service_get(), paths->im_catalog_path), TAG,
                        "Create IM session state");
    s_app->audio_owned = !audio_hub_is_started();
    if (s_app->audio_owned)
        app_claw_audio_start_service();

#if CONFIG_APP_CLAW_EVENT_ROUTER
    router_config.runtime = app_lua_runtime_get();
    router_config.rules_path = paths->router_rules_path;
    router_config.recovery_rules_path = paths->router_recovery_path;
#endif

#if CONFIG_APP_CLAW_EVENT_ROUTER
    ESP_RETURN_ON_ERROR(app_event_router_create(&router_config), TAG, "Failed to init event router");
#endif

#if CONFIG_APP_CLAW_SCHEDULER
    if (!strcmp(config->scheduler_enabled, "true"))
        ESP_RETURN_ON_ERROR(claw_scheduler_create(
                                &(claw_scheduler_config_t){
                                    .schedules_path = paths->scheduler_rules_path,
                                    .recovery_schedules_path = paths->scheduler_recovery_path,
                                    .tick_ms = 1000,
                                    .max_items = 32,
                                    .task_stack_size = 6144,
                                    .task_priority = 5,
                                    .task_core = tskNO_AFFINITY,
                                    .publish_event = app_scheduler_publish,
                                    .persist_after_fire = true,
                                },
                                &s_app->scheduler),
                            TAG, "Failed to create scheduler");
#endif
#if CONFIG_APP_CLAW_EVENT_ROUTER
    ESP_RETURN_ON_ERROR(app_im_gateway_create(app_claw_handle_im_gateway_inbound, NULL), TAG,
                        "Failed to configure IM Gateway ingress");
#else
    ESP_RETURN_ON_ERROR(app_im_gateway_create(NULL, NULL), TAG, "Create IM Gateway");
#endif
    ESP_RETURN_ON_ERROR(app_lua_runtime_prepare(config, paths), TAG, "Failed to register Lua modules");
    ESP_RETURN_ON_ERROR(claw_lua_runtime_start(app_lua_runtime_get()), TAG, "Failed to start Lua runtime");

    ESP_RETURN_ON_ERROR(claw_skill_init(&(claw_skill_config_t){
                            .session_state_root_dir = paths->skill_state_root_dir,
                            .max_file_bytes = 64 * 1024,
                        }),
                        TAG, "Failed to initialize C skill registry");
    ESP_RETURN_ON_ERROR(claw_skill_add_directory(paths->skills_root_dir), TAG, "Failed to register writable skills");
    ESP_RETURN_ON_ERROR(claw_skill_add_directory(paths->system_skills_root_dir), TAG,
                        "Failed to register system skills");
    ESP_RETURN_ON_ERROR(claw_skill_reload_registry(), TAG, "Failed to load C skill registry");
#if CONFIG_APP_CLAW_LUA_RUNTIME
    ESP_RETURN_ON_ERROR(init_apps(paths), TAG, "Failed to init Apps");
#endif

    ESP_RETURN_ON_ERROR(app_claw_validate_endpoint(config), TAG, "Invalid LLM endpoint");
    agent_config.persistence_dir = paths->agent_root_dir;
    agent_config.skills_root_dir = paths->skills_root_dir;
    agent_config.system_skills_root_dir = paths->system_skills_root_dir;
    agent_config.lua_runtime = app_lua_runtime_get();
    agent_config.resolve_tool_route = app_agent_service_resolve_tool_route;
    agent_config.tool_route_ctx = app_agent_service_get();

    ESP_LOGI(TAG, "Initializing AgentSystem backend=%s base_url=%s model=%s token=%s",
             config->llm_backend_type[0] ? config->llm_backend_type : "(unbound)",
             config->llm_base_url[0] ? config->llm_base_url : "(empty)",
             config->llm_model[0] ? config->llm_model : "(empty)", config->llm_api_key[0] ? "configured" : "missing");
    ESP_RETURN_ON_ERROR(claw_agent_init(&agent_config), TAG, "Failed to initialize AgentSystem");
    s_app->agent_initialized = true;
    if (config->llm_backend_type[0] || config->llm_model[0] || config->llm_base_url[0] || config->llm_api_key[0]) {
        claw_agent_api_config_t api;
        app_claw_fill_api_config(config, &api);
        ESP_RETURN_ON_ERROR(claw_agent_link_api(&api, CLAW_AGENT_API_PURPOSE_ROOT_AGENT, true), TAG,
                            "Failed to link root API");
    }
    ESP_RETURN_ON_ERROR(claw_agent_start(), TAG, "Failed to start AgentSystem");

#if CONFIG_APP_CLAW_EVENT_ROUTER
    ESP_RETURN_ON_ERROR(claw_event_router_start(app_event_router_get()), TAG, "Failed to start event router");
#endif
#if CONFIG_APP_CLAW_SCHEDULER
    if (s_app->scheduler)
        ESP_RETURN_ON_ERROR(claw_scheduler_start(s_app->scheduler), TAG, "Failed to start scheduler");
#endif

#if CONFIG_APP_CLAW_TIME_SYNC
    if (s_app->time_sync)
        ESP_RETURN_ON_ERROR(claw_time_sync_start(s_app->time_sync), TAG, "Start time synchronization service");
#endif

    ESP_RETURN_ON_ERROR(app_im_gateway_configure(config, NULL, paths->im_attachment_root), TAG,
                        "Configure native IM backends");

#if CONFIG_APP_CLAW_ENABLE_CLI
    ESP_RETURN_ON_ERROR(app_claw_cli_start(registry), TAG, "Failed to start CLI");
#endif
#if CONFIG_APP_CLAW_EVENT_ROUTER
    ESP_RETURN_ON_ERROR(app_claw_publish_startup_event(), TAG, "Failed to publish startup event");
#endif

    return ESP_OK;
}

esp_err_t app_claw_start(const app_claw_config_t *config, claw_hw_registry_handle_t registry)
{
    if (!config || !registry)
        return ESP_ERR_INVALID_ARG;
    ESP_RETURN_ON_ERROR(app_service_config_validate(config), TAG, "Invalid service configuration");
    ESP_RETURN_ON_ERROR(app_claw_validate_endpoint(config), TAG, "Invalid LLM endpoint");
    ESP_RETURN_ON_ERROR(app_claw_ensure_config_lock(), TAG, "Create application owner");
    app_claw_state_t *app = atomic_load(&s_app);
    xSemaphoreTake(app->updates, portMAX_DELAY);
    if (app->start_attempted || atomic_load(&app->stopping)) {
        xSemaphoreGive(app->updates);
        return ESP_ERR_INVALID_STATE;
    }
    app->start_attempted = true; // One terminal lifecycle per boot; settings remain available after stop.
    esp_err_t err = app_claw_start_inner(config, registry);
    if (err == ESP_OK)
        err = app_lifecycle_open(app->lifecycle);
    if (err == ESP_OK)
        atomic_store(&app->running, true);
    xSemaphoreGive(app->updates);
    if (err != ESP_OK) {
        esp_err_t cleanup = app_claw_stop(15000);
        if (cleanup != ESP_OK)
            ESP_LOGE(TAG, "Startup cleanup retained live objects: %s; retry app_claw_stop", esp_err_to_name(cleanup));
        return err;
    }
    ESP_LOGI(TAG, "App Claw runtime started");
    return ESP_OK;
}

// No caller may acquire a new service lease here. All deletion happens after
// ingress, native streams and VM finalizers have drained; failures retain owners.
static esp_err_t app_claw_drain_locked(app_claw_state_t *app, int64_t deadline)
{
#if CONFIG_APP_CLAW_SYSTEM_UI_ENABLE
    ESP_RETURN_ON_ERROR(system_ui_quiesce(app_lifecycle_remaining_ms(deadline)), TAG, "Drain System UI");
#endif
#if CONFIG_APP_CLAW_TIME_SYNC
    if (app->time_sync)
        ESP_RETURN_ON_ERROR(claw_time_sync_stop(app->time_sync, app_lifecycle_remaining_ms(deadline)), TAG,
                            "Drain time sync");
#endif
#if CONFIG_APP_CLAW_SCHEDULER
    if (app->scheduler)
        ESP_RETURN_ON_ERROR(claw_scheduler_stop(app->scheduler, app_lifecycle_remaining_ms(deadline)), TAG,
                            "Drain scheduler");
#endif
    ESP_RETURN_ON_ERROR(app_im_gateway_stop(app_lifecycle_remaining_ms(deadline)), TAG, "Drain IM ingress and sends");
    ESP_RETURN_ON_ERROR(app_mcp_stop(), TAG, "Drain MCP requests");
#if CONFIG_APP_CLAW_EVENT_ROUTER
    if (app_event_router_get())
        ESP_RETURN_ON_ERROR(claw_event_router_stop(app_event_router_get(), app_lifecycle_remaining_ms(deadline)), TAG,
                            "Drain router");
#endif
    static const claw_execution_context_t shutdown_context = {.source=CLAW_EXECUTION_SERVICE,.principal="application-shutdown"};
    if (app_lua_runtime_get())
        ESP_RETURN_ON_ERROR(claw_lua_runtime_cancel_all(app_lua_runtime_get(), NULL, &shutdown_context), TAG, "Cancel Lua work");
    ESP_RETURN_ON_ERROR(app_agent_service_stop(app_lifecycle_remaining_ms(deadline)), TAG, "Drain Agent streams");
    if (app->agent_initialized) {
        ESP_RETURN_ON_ERROR(claw_agent_stop(), TAG, "Stop Agent tools");
        esp_err_t err = claw_agent_deinit();
        app->agent_initialized = false; // C ABI releases state even when deactivation reports failure.
        ESP_RETURN_ON_ERROR(err, TAG, "Deinitialize Agent");
    }
    if (app_lua_runtime_get())
        ESP_RETURN_ON_ERROR(claw_lua_runtime_stop(app_lua_runtime_get(), app_lifecycle_remaining_ms(deadline)), TAG,
                            "Drain Lua jobs");
#if CONFIG_APP_CLAW_ENABLE_CLI
    ESP_RETURN_ON_ERROR(app_claw_cli_join(app_lifecycle_remaining_ms(deadline)), TAG, "Join console");
    ESP_RETURN_ON_ERROR(app_claw_cli_delete(), TAG, "Delete console");
#endif
    ESP_RETURN_ON_ERROR(app_lua_runtime_delete(), TAG, "Delete Lua runtime");
#if CONFIG_APP_CLAW_EVENT_ROUTER
    ESP_RETURN_ON_ERROR(app_event_router_delete(app_lifecycle_remaining_ms(deadline)), TAG, "Delete router");
#endif
    ESP_RETURN_ON_ERROR(app_mcp_delete(), TAG, "Delete MCP services");
    ESP_RETURN_ON_ERROR(app_im_gateway_delete(), TAG, "Delete IM platforms and gateway");
    ESP_RETURN_ON_ERROR(app_im_session_delete(), TAG, "Delete IM session state");
    ESP_RETURN_ON_ERROR(app_agent_service_delete(), TAG, "Delete Agent service");
#if CONFIG_APP_CLAW_SCHEDULER
    if (app->scheduler) {
        ESP_RETURN_ON_ERROR(claw_scheduler_delete(app->scheduler), TAG, "Delete scheduler");
        app->scheduler = NULL;
    }
#endif
#if CONFIG_APP_CLAW_TIME_SYNC
    if (app->time_sync) {
        ESP_RETURN_ON_ERROR(claw_time_sync_delete(app->time_sync), TAG, "Delete time sync");
        app->time_sync = NULL;
    }
#endif
    claw_skill_deinit();
    app_registry_deinit();
    if (app->audio_owned) {
        ESP_RETURN_ON_ERROR(audio_hub_stop(), TAG, "Stop application audio hub");
        app->audio_owned = false;
    }
    return ESP_OK;
}
static esp_err_t app_claw_drain(void *ctx, int64_t deadline)
{
    app_claw_state_t *app = ctx;
    TickType_t wait = pdMS_TO_TICKS(app_lifecycle_remaining_ms(deadline));
    if (xSemaphoreTake(app->updates, wait) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    esp_err_t err = app_claw_drain_locked(app, deadline);
    xSemaphoreGive(app->updates);
    return err;
}

esp_err_t app_claw_update_config(const app_claw_config_t *config)
{
    if (!config)
        return ESP_ERR_INVALID_ARG;
    if (!app_claw_is_running())
        return ESP_ERR_INVALID_STATE;
    ESP_RETURN_ON_ERROR(app_service_config_validate(config), TAG, "Invalid native service settings");
    ESP_RETURN_ON_ERROR(app_claw_validate_endpoint(config), TAG, "Invalid LLM endpoint");
    app_claw_config_t *previous = malloc(sizeof(*previous));
    if (!previous)
        return ESP_ERR_NO_MEM;
    // Serialize reconfiguration without holding the reader lock during network
    // shutdown, module updates or Agent calls. The callback path may read config.
    xSemaphoreTake(s_app->updates, portMAX_DELAY);
    if (!app_claw_is_running()) {
        xSemaphoreGive(s_app->updates);
        free(previous);
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
    *previous = s_app->config;
    xSemaphoreGive(s_app->config_lock);
    claw_agent_api_config_t api_config;
    app_claw_fill_api_config(config, &api_config);
    bool llm_changed = app_llm_config_changed(previous, config);
    bool rollback_failed = false;
    esp_err_t err = app_im_gateway_configure(config, previous, NULL);
    if (err == ESP_OK && llm_changed)
        err = app_lua_modules_update_config(app_lua_runtime_get(), config);
    if (err == ESP_OK && llm_changed)
        err = claw_agent_link_api(&api_config, CLAW_AGENT_API_PURPOSE_ROOT_AGENT, true);
    if (err == ESP_OK) {
        xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
        s_app->config = *config;
        s_app->config_valid = true;
        xSemaphoreGive(s_app->config_lock);
    } else {
        esp_err_t rollback = app_im_gateway_configure(previous, config, NULL);
        if (rollback == ESP_OK && llm_changed)
            rollback = app_lua_modules_update_config(app_lua_runtime_get(), previous);
        rollback_failed = rollback != ESP_OK;
        if (rollback_failed)
            ESP_LOGE(TAG, "Failed to restore service configuration: %s", esp_err_to_name(rollback));
    }
    xSemaphoreGive(s_app->updates);
    free(previous);
    if (rollback_failed) {
        // A failed restore cannot be advertised as the prior, consistent runtime.
        esp_err_t stopped = app_claw_stop(15000);
        if (stopped != ESP_OK)
            ESP_LOGE(TAG, "Configuration rollback shutdown retained objects: %s", esp_err_to_name(stopped));
    }
    return err;
}

esp_err_t app_claw_apply_config(const app_claw_config_t *config)
{
    app_claw_save_config_fn save_config = NULL;
    void *save_user_ctx = NULL;
    esp_err_t err;

    if (!config) {
        return ESP_ERR_INVALID_ARG;
    }
    ESP_RETURN_ON_ERROR(app_claw_ensure_config_lock(), TAG, "config lock unavailable");

    xSemaphoreTake(s_app->config_lock, portMAX_DELAY);
    save_config = s_app->save_config;
    save_user_ctx = s_app->save_config_ctx;
    xSemaphoreGive(s_app->config_lock);

    if (save_config) {
        err = save_config(config, save_user_ctx);
        if (err != ESP_OK) {
            return err;
        }
    }
    return app_claw_update_config(config);
}
