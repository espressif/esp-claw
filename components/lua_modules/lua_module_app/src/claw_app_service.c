#include "claw_app_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#define APP_SERVICE_REPLACE_WAIT_US 500000
#define APP_SERVICE_LOCK_MS 1000
struct claw_app_service_t { claw_lua_runtime_handle_t runtime; SemaphoreHandle_t lock; };
typedef struct { const char *id; char *directory, *entry, *args; } app_lookup_t;
static esp_err_t lookup(const app_registry_entry_t *entry, void *ctx)
{
    app_lookup_t *result = ctx;
    if (strcmp(result->id, entry->app_id)) return ESP_OK;
    result->directory = strdup(entry->app_dir);
    result->entry = strdup(entry->entry);
    result->args = strdup(entry->args_json);
    return result->directory && result->entry && result->args ? ESP_OK : ESP_ERR_NO_MEM;
}
static void lookup_free(app_lookup_t *entry) { free(entry->directory); free(entry->entry); free(entry->args); }
static esp_err_t active_app(claw_app_service_handle_t h, const char *id)
{
    app_lookup_t entry = {.id = id};
    esp_err_t err = app_registry_foreach(lookup, &entry);
    char *text = NULL;
    const claw_execution_context_t host = {.source = CLAW_EXECUTION_SERVICE, .principal = "app-management"};
    if (err == ESP_OK && entry.directory) err = claw_lua_runtime_list(h->runtime, &host, &text);
    cJSON *jobs = text ? cJSON_Parse(text) : NULL;
    if (text && !jobs) err = ESP_ERR_NO_MEM;
    const cJSON *job;
    cJSON_ArrayForEach(job, jobs) {
        const char *path = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "path"));
        const char *status = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(job, "status"));
        size_t bytes = strlen(entry.directory);
        if (path && status && !strncmp(path, entry.directory, bytes) && path[bytes] == '/' &&
            (!strcmp(status, "queued") || !strcmp(status, "running") || !strcmp(status, "stopping"))) {
            err = CLAW_LUA_ERR_BUSY; break;
        }
    }
    free(text); cJSON_Delete(jobs); lookup_free(&entry);
    return err;
}
esp_err_t claw_app_service_create(const claw_app_service_config_t *config, claw_app_service_handle_t *out)
{
    if (!config || !config->runtime || !out) return ESP_ERR_INVALID_ARG;
    *out = NULL;
    claw_app_service_handle_t h = calloc(1, sizeof(*h));
    if (!h) return ESP_ERR_NO_MEM;
    h->runtime = config->runtime;
    h->lock = xSemaphoreCreateMutex();
    if (!h->lock) { free(h); return ESP_ERR_NO_MEM; }
    *out = h;
    return ESP_OK;
}
esp_err_t claw_app_service_delete(claw_app_service_handle_t h)
{
    if (h) { vSemaphoreDelete(h->lock); free(h); }
    return ESP_OK;
}
static esp_err_t append(const app_registry_entry_t *entry, void *ctx)
{
    cJSON *item = cJSON_CreateObject();
    if (!item || !cJSON_AddStringToObject(item, "app_id", entry->app_id) ||
        !cJSON_AddStringToObject(item, "directory", entry->app_dir) || !cJSON_AddStringToObject(item, "entry", entry->entry) ||
        !cJSON_AddStringToObject(item, "display_name", entry->display_name) ||
        !cJSON_AddStringToObject(item, "manage_mode", entry->manage_mode == APP_REGISTRY_MANAGE_MODE_RUNTIME ? "runtime" : "readonly") ||
        !cJSON_AddBoolToObject(item, "visible", entry->visible)) { cJSON_Delete(item); return ESP_ERR_NO_MEM; }
    cJSON_AddItemToArray(ctx, item);
    return ESP_OK;
}
esp_err_t claw_app_service_list(claw_app_service_handle_t h, char **out_json)
{
    if (!h || !out_json) return ESP_ERR_INVALID_ARG;
    *out_json = NULL;
    cJSON *items = cJSON_CreateArray();
    esp_err_t err = items ? app_registry_foreach(append, items) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) { *out_json = cJSON_PrintUnformatted(items); if (!*out_json) err = ESP_ERR_NO_MEM; }
    cJSON_Delete(items);
    return err;
}
esp_err_t claw_app_service_start(claw_app_service_handle_t h, const char *id, const char *args_json,
    bool replace, const claw_execution_context_t *context, claw_lua_job_id_t out_id)
{
    if (!h || !app_registry_id_is_valid(id) || !context || !out_id) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    app_lookup_t entry = {.id = id};
    esp_err_t err = app_registry_foreach(lookup, &entry);
    if (err == ESP_OK && !entry.entry) err = ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) {
        char name[CLAW_LUA_JOB_NAME_SIZE];
        snprintf(name, sizeof(name), "app:%.*s", (int)sizeof(name) - 5, id);
        const claw_lua_request_t request = {.path = entry.entry, .args_json = args_json ? args_json : entry.args,
            .name = name, .exclusive = "display", .replace = replace, .timeout_set = true, .timeout_ms = 0};
        int64_t deadline = esp_timer_get_time() + APP_SERVICE_REPLACE_WAIT_US;
        do {
            err = claw_lua_runtime_submit(h->runtime, &request, context, out_id);
            if (err != CLAW_LUA_ERR_BUSY || !replace) break;
            vTaskDelay(pdMS_TO_TICKS(20));
        } while (esp_timer_get_time() < deadline);
    }
    lookup_free(&entry);
    xSemaphoreGive(h->lock);
    return err;
}
esp_err_t claw_app_service_publish(claw_app_service_handle_t h, const char *id)
{
    if (!h || !app_registry_id_is_valid(id)) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = active_app(h, id);
    if (err == ESP_OK) err = app_registry_publish(id);
    xSemaphoreGive(h->lock);
    return err;
}
esp_err_t claw_app_service_install(claw_app_service_handle_t h, const app_registry_install_config_t *config,
    app_registry_install_result_t *out)
{
    if (!h || !config || !app_registry_id_is_valid(config->app_id)) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = active_app(h, config->app_id);
    if (err == ESP_OK) err = app_registry_install(config, out);
    xSemaphoreGive(h->lock);
    return err;
}
esp_err_t claw_app_service_remove(claw_app_service_handle_t h, const char *id, const char *expected)
{
    if (!h || !app_registry_id_is_valid(id)) return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) return ESP_ERR_TIMEOUT;
    esp_err_t err = active_app(h, id);
    char revision[APP_PACKAGE_REVISION_SIZE];
    if (err == ESP_OK && expected) {
        err = app_registry_revision(id, revision);
        if (err == ESP_OK && strcmp(revision, expected)) err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) err = app_registry_remove(id);
    xSemaphoreGive(h->lock);
    return err;
}
