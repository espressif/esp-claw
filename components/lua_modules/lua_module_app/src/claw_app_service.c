/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_app_service.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#define APP_SERVICE_REPLACE_WAIT_US 1500000
#define APP_SERVICE_LOCK_MS 1000
#define APP_SERVICE_ID_BYTES 64
#define APP_SERVICE_DESKTOP_PRINCIPAL "launcher"
#define APP_REPLY_LIMIT 32
#define APP_REPLY_TIMEOUT_US (30LL * 1000000)
static const char command_type;

static const claw_execution_context_t s_desktop_context = {
    .source = CLAW_EXECUTION_SERVICE,
    .approval_policy = CLAW_APPROVAL_DENY,
    .principal = APP_SERVICE_DESKTOP_PRINCIPAL,
};

typedef struct app_instance_t {
    struct app_instance_t *next;
    char *id;
    char *principal;
    claw_execution_source_t source;
    uint64_t session_id;
    claw_lua_job_id_t job;
    claw_lua_ipc_handle_t endpoint;
    cJSON *commands;
    bool background;
} app_instance_t;
typedef struct command_reply_t {
    struct command_reply_t *next;
    claw_app_command_id_t id;
    claw_lua_job_id_t sender, target;
    char *principal, *result;
    uint64_t session;
    int64_t expires;
    bool received, closed;
} command_reply_t;
struct claw_app_service_t {
    claw_lua_runtime_handle_t runtime;
    SemaphoreHandle_t lock, commands_lock;
    app_instance_t *instances;
    command_reply_t *replies;
    uint64_t next_id;
    char outgoing[CLAW_APP_COMMAND_BYTES + 1]; // Owned by commands_lock, including the encoder's NUL.
};
static app_instance_t *find_instance(claw_app_service_handle_t h, const char *id, bool by_job);
typedef struct {
    const char *id;
    char *directory, *entry, *args;
    app_instance_t *instance;
} app_lookup_t;
static void instance_free(app_instance_t *instance)
{
    if (!instance) {
        return;
    }
    claw_lua_ipc_release(instance->endpoint);
    cJSON_Delete(instance->commands);
    free(instance->principal);
    free(instance->id);
    free(instance);
}

static bool instance_owned(const app_instance_t *instance, const claw_execution_context_t *context)
{
    return instance && context && context->principal && instance->principal &&
           instance->source == context->source && instance->session_id == context->session_id &&
           !strcmp(instance->principal, context->principal);
}

static void reply_free(command_reply_t *reply)
{
    free(reply->principal);
    free(reply->result);
    free(reply);
}

// Called with commands_lock. Terminal endpoints cannot be reopened on restart.
static void prune(claw_app_service_handle_t h)
{
    int64_t now = esp_timer_get_time();
    for (command_reply_t **p = &h->replies; *p;) {
        command_reply_t *r = *p;
        if (now < r->expires + APP_REPLY_TIMEOUT_US) {
            p = &r->next;
            continue;
        }
        *p = r->next;
        reply_free(r);
    }
    for (app_instance_t **p = &h->instances; *p;) {
        app_instance_t *i = *p;
        if (!claw_lua_ipc_is_closed(i->endpoint)) {
            p = &i->next;
            continue;
        }
        for (command_reply_t *r = h->replies; r; r = r->next) {
            if (!strcmp(r->target, i->job)) {
                r->closed = true;
            }
        }
        *p = i->next;
        instance_free(i);
    }
}

static esp_err_t lookup(const app_registry_entry_t *entry, void *ctx)
{
    app_lookup_t *result = ctx;
    if (strcmp(result->id, entry->app_id)) {
        return ESP_OK;
    }
    result->directory = strdup(entry->app_dir);
    result->entry = strdup(entry->entry);
    result->args = strdup(entry->args_json);
    if (result->instance) {
        result->instance->id = strdup(entry->app_id);
        result->instance->background = entry->background;
        if (entry->commands_json) {
            result->instance->commands = cJSON_Parse(entry->commands_json);
        }
        if (!result->instance->id || (entry->commands_json && !result->instance->commands)) {
            return ESP_ERR_NO_MEM;
        }
    }
    return result->directory && result->entry && result->args ? ESP_OK : ESP_ERR_NO_MEM;
}

static void lookup_free(app_lookup_t *entry)
{
    free(entry->directory);
    free(entry->entry);
    free(entry->args);
}

static esp_err_t active_app(claw_app_service_handle_t h, const char *id)
{
    app_lookup_t entry = {.id = id};
    esp_err_t err = app_registry_foreach(lookup, &entry);
    char *text = NULL;
    const claw_execution_context_t host = {.source = CLAW_EXECUTION_SERVICE, .principal = "app-management"};
    if (err == ESP_OK && entry.directory) {
        err = claw_lua_runtime_list(h->runtime, &host, &text);
    }
    cJSON *jobs = text ? cJSON_Parse(text) : NULL;
    if (text && !jobs) {
        err = ESP_ERR_NO_MEM;
    }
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
    if (!config || !config->runtime || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_app_service_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->runtime = config->runtime;
    h->lock = xSemaphoreCreateMutex();
    h->commands_lock = xSemaphoreCreateMutex();
    if (!h->lock || !h->commands_lock) {
        claw_app_service_delete(h);
        return ESP_ERR_NO_MEM;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_app_service_delete(claw_app_service_handle_t h)
{
    if (h) {
        while (h->instances) {
            app_instance_t *i = h->instances;
            h->instances = i->next;
            instance_free(i);
        }
        while (h->replies) {
            command_reply_t *r = h->replies;
            h->replies = r->next;
            reply_free(r);
        }
        if (h->commands_lock) {
            vSemaphoreDelete(h->commands_lock);
        }
        if (h->lock) {
            vSemaphoreDelete(h->lock);
        }
        free(h);
    }
    return ESP_OK;
}

static esp_err_t append(const app_registry_entry_t *entry, void *ctx)
{
    cJSON *item = cJSON_CreateObject();
    if (!item || !cJSON_AddStringToObject(item, "app_id", entry->app_id) ||
            !cJSON_AddStringToObject(item, "directory", entry->app_dir) || !cJSON_AddStringToObject(item, "entry", entry->entry) ||
            !cJSON_AddStringToObject(item, "display_name", entry->display_name) ||
            !cJSON_AddStringToObject(item, "run_mode", entry->background ? "background" : "foreground") ||
            !cJSON_AddStringToObject(item, "manage_mode", entry->manage_mode == APP_REGISTRY_MANAGE_MODE_RUNTIME ? "runtime" : "readonly") ||
            !cJSON_AddBoolToObject(item, "visible", entry->visible)) {
        cJSON_Delete(item);
        return ESP_ERR_NO_MEM;
    }
    cJSON_AddItemToArray(ctx, item);
    return ESP_OK;
}

const claw_execution_context_t *claw_app_service_desktop_context(void)
{
    return &s_desktop_context;
}

esp_err_t claw_app_service_list(claw_app_service_handle_t h, char **out_json)
{
    if (!h || !out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    cJSON *items = cJSON_CreateArray();
    esp_err_t err = items ? app_registry_foreach(append, items) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        xSemaphoreTake(h->commands_lock, portMAX_DELAY);
        prune(h);
        cJSON *item;
        cJSON_ArrayForEach(item, items) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(item, "app_id"));
            bool running = id && find_instance(h, id, false) != NULL;
            if (!cJSON_AddBoolToObject(item, "running", running)) {
                err = ESP_ERR_NO_MEM;
                break;
            }
        }
        xSemaphoreGive(h->commands_lock);
    }
    if (err == ESP_OK) {
        *out_json = cJSON_PrintUnformatted(items);
        if (!*out_json) {
            err = ESP_ERR_NO_MEM;
        }
    }
    cJSON_Delete(items);
    return err;
}

esp_err_t claw_app_service_start(claw_app_service_handle_t h, const char *id, const char *args_json,
                                 claw_app_start_mode_t mode, const claw_execution_context_t *context,
                                 claw_lua_job_id_t out_id)
{
    if (!h || !app_registry_id_is_valid(id) || !context || !out_id ||
            (mode != CLAW_APP_START_STRICT && mode != CLAW_APP_START_REPLACE &&
             mode != CLAW_APP_START_REUSE_OR_REPLACE)) {
        return ESP_ERR_INVALID_ARG;
    }
    app_instance_t *instance = NULL;
    app_lookup_t entry = {0};
    esp_err_t err = ESP_OK;
    bool allow_reuse = (mode == CLAW_APP_START_REUSE_OR_REPLACE);
    int64_t deadline = esp_timer_get_time() + APP_SERVICE_REPLACE_WAIT_US;
    bool cancel_sent = false;
    claw_lua_job_id_t cancelled_job = {0};
    for (;;) {
        if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        instance = calloc(1, sizeof(*instance));
        if (instance) {
            instance->source = context->source;
            instance->session_id = context->session_id;
            instance->principal = context->principal ? strdup(context->principal) : NULL;
        }
        entry = (app_lookup_t) {
            .id = id, .instance = instance
        };
        // Keep h->lock across registry lookup and submission so install/remove/publish cannot race start.
        err = (instance && instance->principal) ? app_registry_foreach(lookup, &entry) : ESP_ERR_NO_MEM;
        if (err == ESP_OK && !entry.entry) {
            err = ESP_ERR_NOT_FOUND;
        }
        if (err != ESP_OK) {
            xSemaphoreGive(h->lock);
            break;
        }
        bool replace = (mode != CLAW_APP_START_STRICT) && !instance->background;
        char name[CLAW_LUA_JOB_NAME_SIZE];
        snprintf(name, sizeof(name), "app:%.*s", (int)sizeof(name) - 5, id);
        const claw_lua_request_t request = {.path = entry.entry, .args_json = args_json ? args_json : entry.args,
                                            .name = strlen(id) + 5 <= sizeof(name) ? name : NULL,
                                            .exclusive = instance->background ? NULL : "display", .replace = replace,
                                            .timeout_set = true, .timeout_ms = 0
                                           };
        const claw_lua_ipc_config_t ipc = {.app_id = id, .background = instance->background,
                                           .depth = instance->commands ? CLAW_IPC_DEFAULT_DEPTH : 0,
                                           .item_bytes = instance->commands ? CLAW_APP_COMMAND_BYTES : 0
                                          };
        claw_lua_job_id_t conflict_job = {0};
        bool has_conflict = false;
        bool can_reuse = false;
        bool can_cancel = false;

        xSemaphoreTake(h->commands_lock, portMAX_DELAY);
        prune(h);
        for (app_instance_t *i = h->instances; i; i = i->next) {
            bool same_app = !strcmp(i->id, id);
            if (!same_app && (instance->background || i->background)) {
                continue;
            }
            has_conflict = true;
            memcpy(conflict_job, i->job, sizeof(conflict_job));
            bool owned = instance_owned(i, context);
            can_reuse = allow_reuse && same_app && owned;
            can_cancel = replace && owned;
            break;
        }
        if (!has_conflict) {
            err = claw_lua_ipc_submit(h->runtime, &request, context, &ipc, out_id, &instance->endpoint);
            if (err == ESP_OK) {
                memcpy(instance->job, out_id, sizeof(instance->job));
                instance->next = h->instances;
                h->instances = instance;
                instance = NULL;
            }
            xSemaphoreGive(h->commands_lock);
            xSemaphoreGive(h->lock);
            // A closing instance may leave h->instances before its VM clears job->active.
            if (err == CLAW_LUA_ERR_BUSY && replace && esp_timer_get_time() < deadline) {
                instance_free(instance);
                instance = NULL;
                lookup_free(&entry);
                entry = (app_lookup_t) {
                    0
                };
                vTaskDelay(pdMS_TO_TICKS(20));
                continue;
            }
            break;
        }
        xSemaphoreGive(h->commands_lock);
        xSemaphoreGive(h->lock);
        instance_free(instance);
        instance = NULL;
        lookup_free(&entry);
        entry = (app_lookup_t) {
            0
        };

        // Check live runtime state outside commands_lock so external cancels/exits are never shadowed.
        if (can_reuse) {
            claw_lua_job_state_t state;
            if (claw_lua_runtime_job_state(h->runtime, CLAW_LUA_JOB_BY_ID, conflict_job, context, &state) == ESP_OK &&
                    state.status != CLAW_LUA_JOB_STOPPING && !claw_lua_job_status_terminal(state.status)) {
                memcpy(out_id, conflict_job, sizeof(conflict_job));
                err = ESP_OK;
                break;
            }
        }
        if (!can_cancel) {
            err = CLAW_LUA_ERR_BUSY;
            break;
        }
        if (!cancel_sent || strcmp(cancelled_job, conflict_job) != 0) {
            esp_err_t cancel_err = claw_lua_runtime_cancel(h->runtime, CLAW_LUA_JOB_BY_ID, conflict_job, context, NULL);
            if (cancel_err != ESP_OK && cancel_err != ESP_ERR_NOT_FOUND) {
                err = CLAW_LUA_ERR_BUSY;
                break;
            }
            memcpy(cancelled_job, conflict_job, sizeof(cancelled_job));
            cancel_sent = true;
        }
        if (esp_timer_get_time() >= deadline) {
            err = CLAW_LUA_ERR_BUSY;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    instance_free(instance);
    lookup_free(&entry);
    return err;
}

esp_err_t claw_app_service_stop(claw_app_service_handle_t h, const char *id,
                                const claw_execution_context_t *context, char *stopped_id, size_t stopped_size)
{
    if (stopped_id && stopped_size) {
        stopped_id[0] = '\0';
    }
    if (!h || !context || (id && !app_registry_id_is_valid(id))) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    xSemaphoreTake(h->commands_lock, portMAX_DELAY);
    prune(h);
    app_instance_t *target = id ? find_instance(h, id, false) : NULL;
    if (!id) {
        for (app_instance_t *i = h->instances; i; i = i->next) {
            if (!i->background) {
                target = i;
                break;
            }
        }
    }
    if (!target) {
        xSemaphoreGive(h->commands_lock);
        xSemaphoreGive(h->lock);
        return ESP_ERR_NOT_FOUND;
    }
    if (!instance_owned(target, context)) {
        xSemaphoreGive(h->commands_lock);
        xSemaphoreGive(h->lock);
        return ESP_ERR_NOT_ALLOWED;
    }
    claw_lua_job_id_t job;
    char found_id[APP_SERVICE_ID_BYTES];
    memcpy(job, target->job, sizeof(job));
    snprintf(found_id, sizeof(found_id), "%s", target->id);
    xSemaphoreGive(h->commands_lock);

    esp_err_t err = claw_lua_runtime_cancel(h->runtime, CLAW_LUA_JOB_BY_ID, job, context, NULL);
    if (err == ESP_OK && stopped_id && stopped_size) {
        snprintf(stopped_id, stopped_size, "%s", found_id);
    }
    xSemaphoreGive(h->lock);
    return err;
}

esp_err_t claw_app_service_status(claw_app_service_handle_t h, const char *job_id,
                                  const claw_execution_context_t *context, char **out_json)
{
    if (!h || !job_id || !job_id[0] || !context || !out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    claw_lua_job_snapshot_t snapshot = {0};
    esp_err_t err = claw_lua_runtime_get(h->runtime, CLAW_LUA_JOB_BY_ID, job_id, context, &snapshot);
    if (err != ESP_OK) {
        return err;
    }
    char *copy = snapshot.json ? strdup(snapshot.json) : NULL;
    claw_lua_runtime_snapshot_free(&snapshot);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    *out_json = copy;
    return ESP_OK;
}

esp_err_t claw_app_service_publish(claw_app_service_handle_t h, const char *id)
{
    if (!h || !app_registry_id_is_valid(id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = active_app(h, id);
    if (err == ESP_OK) {
        err = app_registry_publish(id);
    }
    xSemaphoreGive(h->lock);
    return err;
}

esp_err_t claw_app_service_install(claw_app_service_handle_t h, const app_registry_install_config_t *config,
                                   app_registry_install_result_t *out)
{
    if (!h || !config || !app_registry_id_is_valid(config->app_id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = active_app(h, config->app_id);
    if (err == ESP_OK) {
        err = app_registry_install(config, out);
    }
    xSemaphoreGive(h->lock);
    return err;
}

esp_err_t claw_app_service_remove(claw_app_service_handle_t h, const char *id, const char *expected)
{
    if (!h || !app_registry_id_is_valid(id)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    esp_err_t err = active_app(h, id);
    char revision[APP_PACKAGE_REVISION_SIZE];
    if (err == ESP_OK && expected) {
        err = app_registry_revision(id, revision);
        if (err == ESP_OK && strcmp(revision, expected)) {
            err = ESP_ERR_INVALID_STATE;
        }
    }
    if (err == ESP_OK) {
        err = app_registry_remove(id);
    }
    xSemaphoreGive(h->lock);
    return err;
}

static app_instance_t *find_instance(claw_app_service_handle_t h, const char *id, bool by_job)
{
    for (app_instance_t *i = h->instances; id && i; i = i->next) {
        if (!strcmp(id, by_job ? i->job : i->id)) {
            return i;
        }
    }
    return NULL;
}

static bool permitted(claw_app_service_handle_t h, const cJSON *acl, const claw_app_command_source_t *source)
{
    const cJSON *item;
    if (source->instance) {
        app_instance_t *sender = find_instance(h, source->instance, true);
        if (!sender) {
            return false;
        }
        cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(acl, "apps"))
        if (!strcmp(item->valuestring, sender->id)) {
            return true;
        }
    } else if (source->rule && source->host && source->host->source == CLAW_EXECUTION_ROUTER && source->host->principal) {
        cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(acl, "rules"))
        if (!strcmp(cJSON_GetObjectItemCaseSensitive(item, "id")->valuestring, source->rule) &&
                !strcmp(cJSON_GetObjectItemCaseSensitive(item, "principal")->valuestring, source->host->principal)) {
            return true;
        }
    }
    return false;
}

static command_reply_t *find_reply(claw_app_service_handle_t h, const char *id)
{
    for (command_reply_t *r = h->replies; r; r = r->next) {
        if (!strcmp(r->id, id)) {
            return r;
        }
    }
    return NULL;
}

static esp_err_t reserve_reply(claw_app_service_handle_t h, const claw_app_command_source_t *source,
                               app_instance_t *target, command_reply_t **out)
{
    unsigned count = 0;
    for (command_reply_t *r = h->replies; r; r = r->next) {
        count++;
    }
    if (count >= APP_REPLY_LIMIT || h->next_id == UINT64_MAX) {
        return CLAW_LUA_ERR_BUSY;
    }
    command_reply_t *r = calloc(1, sizeof(*r));
    if (!r) {
        return ESP_ERR_NO_MEM;
    }
    if (source->instance) {
        memcpy(r->sender, source->instance, sizeof(r->sender));
    } else {
        r->principal = strdup(source->host->principal);
        if (!r->principal) {
            reply_free(r);
            return ESP_ERR_NO_MEM;
        }
        r->session = source->host->session_id;
    }
    memcpy(r->target, target->job, sizeof(r->target));
    snprintf(r->id, sizeof(r->id), "%016" PRIx64, ++h->next_id);
    r->expires = esp_timer_get_time() + APP_REPLY_TIMEOUT_US;
    *out = r;
    return ESP_OK;
}

esp_err_t claw_app_service_send_command(claw_app_service_handle_t h, const claw_app_command_source_t *source,
                                        const char *id, const char *command, const char *payload, claw_app_command_id_t reply_id)
{
    if (!h || !source || !app_registry_id_is_valid(id) || !app_registry_id_is_valid(command) || !payload) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(payload) >= CLAW_APP_COMMAND_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (xSemaphoreTake(h->commands_lock, source->rule ? 0 : pdMS_TO_TICKS(APP_SERVICE_LOCK_MS)) != pdTRUE) {
        return source->rule ? ESP_ERR_NOT_FINISHED : ESP_ERR_TIMEOUT;
    }
    prune(h);
    app_instance_t *target = find_instance(h, id, false);
    esp_err_t err = target ? ESP_OK : ESP_ERR_NOT_FOUND;
    command_reply_t *r = NULL;
    if (target && !permitted(h, cJSON_GetObjectItemCaseSensitive(target->commands, command), source)) {
        err = ESP_ERR_NOT_ALLOWED;
    }
    if (err == ESP_OK && reply_id) {
        err = reserve_reply(h, source, target, &r);
    }
    if (err == ESP_OK) {
        // Identifiers are validated ASCII. Payload is one encoded value from a trusted binding.
        memset(h->outgoing, 0, CLAW_APP_COMMAND_ID_SIZE);
        if (r) {
            memcpy(h->outgoing, r->id, sizeof(r->id));
        }
        size_t capacity = sizeof(h->outgoing) - CLAW_APP_COMMAND_ID_SIZE;
        int bytes = snprintf(h->outgoing + CLAW_APP_COMMAND_ID_SIZE, capacity,
                             "{\"command\":\"%s\",\"payload\":%s%s%s%s}", command, payload,
                             r ? ",\"command_id\":\"" : "", r ? r->id : "", r ? "\"" : "");
        if (bytes < 0 || (size_t)bytes >= capacity) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            err = claw_lua_ipc_send_typed(target->endpoint, &command_type, h->outgoing,
                                          CLAW_APP_COMMAND_ID_SIZE + (size_t)bytes);
        }
    }
    if (r) {
        if (err == ESP_OK) {
            memcpy(reply_id, r->id, sizeof(r->id));
            r->next = h->replies;
            h->replies = r;
        } else {
            reply_free(r);
        }
    }
    xSemaphoreGive(h->commands_lock);
    return err == ESP_ERR_INVALID_STATE ? ESP_ERR_NOT_FOUND : err;
}

esp_err_t claw_app_service_receive_command(claw_app_service_handle_t h, claw_lua_ipc_handle_t endpoint,
                                           char *buffer, size_t capacity, size_t *length)
{
    if (!h || !endpoint || !buffer || !length) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->commands_lock, portMAX_DELAY);
    esp_err_t err = claw_lua_ipc_recv_typed(endpoint, &command_type, buffer, capacity, length);
    if (err == ESP_OK && buffer[0]) {
        command_reply_t *r = find_reply(h, buffer);
        if (!r || esp_timer_get_time() >= r->expires) {
            err = ESP_ERR_TIMEOUT;
        } else {
            r->received = true;
        }
    }
    xSemaphoreGive(h->commands_lock);
    return err;
}

esp_err_t claw_app_service_reply(claw_app_service_handle_t h, const char *instance, const char *id, const char *json)
{
    if (!h || !id || !json || !instance) {
        return ESP_ERR_NOT_ALLOWED;
    }
    if (strlen(json) >= CLAW_APP_COMMAND_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    xSemaphoreTake(h->commands_lock, portMAX_DELAY);
    prune(h);
    command_reply_t *r = find_reply(h, id);
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (r && !strcmp(r->target, instance) && r->received && !r->closed) {
        if (r->result) {
            err = ESP_ERR_INVALID_STATE;
        } else if (esp_timer_get_time() >= r->expires) {
            err = ESP_ERR_TIMEOUT;
        } else {
            r->result = strdup(json);
            err = r->result ? ESP_OK : ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(h->commands_lock);
    return err;
}

esp_err_t claw_app_service_command_result(claw_app_service_handle_t h, const claw_app_command_source_t *source,
                                          const char *id, char **out)
{
    if (!h || !source || !id || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    xSemaphoreTake(h->commands_lock, portMAX_DELAY);
    prune(h);
    command_reply_t *r = find_reply(h, id);
    bool authorized = r && (source->instance ? !strcmp(r->sender, source->instance) :
                            r->principal && source->host && (source->host->source == CLAW_EXECUTION_CONSOLE ||
                                                             (source->host->source == CLAW_EXECUTION_ROUTER && source->host->session_id == r->session &&
                                                              source->host->principal && !strcmp(r->principal, source->host->principal))));
    esp_err_t err = ESP_ERR_NOT_FOUND;
    if (authorized) {
        const char *status = r->result ? "replied" : !r->closed && esp_timer_get_time() < r->expires ?
                             "pending" : r->received ? "unknown" : "not_delivered";
        err = asprintf(out, "{\"status\":\"%s\"%s%s}", status, r->result ? ",\"value\":" : "", r->result ? r->result : "") < 0 ?
              ESP_ERR_NO_MEM : ESP_OK;
    }
    xSemaphoreGive(h->commands_lock);
    return err;
}
