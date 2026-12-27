/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_config_priv.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"
#if CONFIG_LLM_TRIAL_ENABLE
#include "llm_settings.h"
#endif

#define CONFIG_PROVIDER_LIMIT 24
#define CONFIG_TASK_STACK 6144
#define CONFIG_JOB_DELAY_MS 150
#define CONFIG_DELETE_POLL_MS 10
typedef enum { CONFIG_APPLIED, CONFIG_APPLYING, CONFIG_SAVED, CONFIG_RESTART, CONFIG_FAILED, CONFIG_UNAVAILABLE } config_state_t;
typedef struct {
    uint32_t revision, active;
    config_state_t state;
    esp_err_t error;
    app_config_ops_t ops;
    void *ctx;
    const void *pending_previous; // Borrowed from the worker under the manager mutex until publication.
    esp_err_t pending_load_err;   // Original load error exposed while repairing a corrupt record.
} provider_state_t;
typedef struct {
    app_config_handle_t owner;
    cJSON *patch;
    uint32_t id;
} config_job_t;
struct app_config_t {
    settings_store_handle_t store;
    SemaphoreHandle_t mutex;
    app_config_options_t options;
    provider_state_t providers[CONFIG_PROVIDER_LIMIT];
    uint32_t operation, operation_components;
    esp_err_t operation_error;
    char message[128];
    bool busy, runtime_ready, booting;
    atomic_bool stopping, exited;
};
static const char *const state_names[] = {"applied", "applying", "saved", "requires_restart", "failed", "unavailable"};

static void lock(app_config_handle_t handle)
{
    xSemaphoreTake(handle->mutex, portMAX_DELAY);
}

static void unlock(app_config_handle_t handle)
{
    xSemaphoreGive(handle->mutex);
}

static int provider_index(const char *id)
{
    for (size_t i = 0; id && i < app_config_provider_count; ++i) {
        if (!strcmp(app_config_providers[i].schema->id, id)) {
            return (int)i;
        }
    }
    return -1;
}

static bool csv_has(const char *csv, const char *word)
{
    if (!csv) {
        return false;
    }
    size_t length = strlen(word);
    while (*csv) {
        while (*csv == ',' || *csv == ' ') {
            ++csv;
        }
        const char *end = strchr(csv, ',');
        if (!end) {
            end = csv + strlen(csv);
        }
        const char *trim = end;
        while (trim > csv && trim[-1] == ' ') {
            --trim;
        }
        if ((size_t)(trim - csv) == length && !memcmp(csv, word, length)) {
            return true;
        }
        csv = *end ? end + 1 : end;
    }
    return false;
}

static esp_err_t load_value(app_config_handle_t handle, size_t index, void *out, uint32_t *revision)
{
    const settings_schema_t *schema = app_config_providers[index].schema;
    const provider_state_t *state = &handle->providers[index];
    if (state->pending_previous) {
        memcpy(out, state->pending_previous, schema->size);
        *revision = state->revision;
        return ESP_OK;
    }
    if (state->pending_load_err != ESP_OK) {
        return state->pending_load_err;
    }
    esp_err_t err = settings_schema_load(handle->store, schema, out, revision);
#if CONFIG_LLM_TRIAL_ENABLE
    // Old records without a provider keep the schema's static fallback.
    if (err == ESP_OK && schema == &llm_settings_schema && *revision == 0) {
        llm_settings_select_trial(out);
    }
#endif
    return err;
}

esp_err_t app_config_read(app_config_handle_t handle, const char *component, void *out, size_t size)
{
    int index = provider_index(component);
    if (!handle || index < 0 || !out || size != app_config_providers[index].schema->size) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t revision;
    lock(handle);
    esp_err_t err = load_value(handle, index, out, &revision);
    unlock(handle);
    return err;
}

esp_err_t app_config_read_field(app_config_handle_t handle, const char *component, const char *field,
                                char *out, size_t capacity)
{
    int index = provider_index(component);
    if (!handle || index < 0 || !field || !out || !capacity) {
        return ESP_ERR_INVALID_ARG;
    }
    const settings_schema_t *schema = app_config_providers[index].schema;
    const settings_field_t *desc = settings_schema_find(schema, field);
    if (!desc) {
        return ESP_ERR_NOT_FOUND;
    }
    void *value = calloc(1, schema->size);
    if (!value) {
        return ESP_ERR_NO_MEM;
    }
    uint32_t revision;
    lock(handle);
    esp_err_t err = load_value(handle, index, value, &revision);
    unlock(handle);
    if (err == ESP_OK) {
        const char *text = (const char *)value + desc->offset;
        if (strlen(text) >= capacity) {
            err = ESP_ERR_INVALID_SIZE;
        } else {
            strlcpy(out, text, capacity);
        }
    }
    memset(value, 0, schema->size);
    free(value);
    value = NULL;
    return err;
}

static bool field_is_lua_public(const settings_field_t *desc)
{
    return desc && (desc->flags & SETTINGS_LUA_PUBLIC) != 0 && (desc->flags & SETTINGS_SECRET) == 0;
}

const settings_field_t *app_config_find_public_field(const char *field, const char **out_component)
{
    if (!field || !field[0]) {
        return NULL;
    }
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        if (!app_config_providers[i].available) {
            continue;
        }
        const settings_schema_t *schema = app_config_providers[i].schema;
        const settings_field_t *desc = settings_schema_find(schema, field);
        if (field_is_lua_public(desc)) {
            if (out_component) {
                *out_component = schema->id;
            }
            return desc;
        }
    }
    return NULL;
}

esp_err_t app_config_read_public_field(app_config_handle_t handle, const char *field, char *out, size_t capacity)
{
    const char *component = NULL;
    if (!handle || !field || !out || !capacity) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!app_config_find_public_field(field, &component)) {
        return ESP_ERR_NOT_FOUND;
    }
    return app_config_read_field(handle, component, field, out, capacity);
}

esp_err_t app_config_foreach_public(app_config_handle_t handle,
                                    void (*cb)(const settings_field_t *field, const char *value, void *arg),
                                    void *arg)
{
    if (!handle || !cb) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        if (!app_config_providers[i].available) {
            continue;
        }
        const settings_schema_t *schema = app_config_providers[i].schema;
        bool has_public = false;
        for (size_t j = 0; j < schema->field_count; ++j) {
            if (field_is_lua_public(&schema->fields[j])) {
                has_public = true;
                break;
            }
        }
        if (!has_public) {
            continue;
        }
        void *value = calloc(1, schema->size);
        if (!value) {
            return ESP_ERR_NO_MEM;
        }
        uint32_t revision = 0;
        lock(handle);
        esp_err_t err = load_value(handle, (int)i, value, &revision);
        unlock(handle);
        if (err == ESP_OK) {
            for (size_t j = 0; j < schema->field_count; ++j) {
                const settings_field_t *desc = &schema->fields[j];
                if (field_is_lua_public(desc)) {
                    cb(desc, (const char *)value + desc->offset, arg);
                }
            }
        }
        memset(value, 0, schema->size);
        free(value);
        value = NULL;
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

void app_config_foreach_public_schema(void (*cb)(const settings_field_t *field, void *arg), void *arg)
{
    if (!cb) {
        return;
    }
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        if (!app_config_providers[i].available) {
            continue;
        }
        const settings_schema_t *schema = app_config_providers[i].schema;
        for (size_t j = 0; j < schema->field_count; ++j) {
            const settings_field_t *desc = &schema->fields[j];
            if (field_is_lua_public(desc)) {
                cb(desc, arg);
            }
        }
    }
}

static bool ops_registered(const app_config_ops_t *ops)
{
    return ops->apply != NULL || (ops->prepare != NULL && ops->finish != NULL);
}

esp_err_t app_config_bind(app_config_handle_t handle, const char *component,
                          const app_config_ops_t *ops, void *ctx)
{
    int index = provider_index(component);
    if (!handle || index < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (ops) {
        bool has_apply = ops->apply != NULL;
        bool has_prepare = ops->prepare != NULL;
        bool has_finish = ops->finish != NULL;
        if ((has_prepare != has_finish) || (has_apply && has_prepare) || !ops_registered(ops)) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    lock(handle);
    provider_state_t *state = &handle->providers[index];
    if (ops) {
        state->ops = *ops;
        state->ctx = ctx;
    } else {
        state->ops = (app_config_ops_t) {
            0
        };
        state->ctx = NULL;
    }
    unlock(handle);
    return ESP_OK;
}

static provider_state_t provider_snapshot_locked(const provider_state_t *state)
{
    // Overlay a live fallback without making a transient display failure a persistent config error.
    provider_state_t snapshot = *state;
    if (state->ops.status && (state->state == CONFIG_APPLIED || state->state == CONFIG_FAILED)) {
        esp_err_t err = state->ops.status(state->ctx);
        if (err != ESP_OK) {
            snapshot.active = 0;
            snapshot.state = CONFIG_FAILED;
            // Preserve a failed operation's error even if the previous value is also unavailable.
            if (snapshot.error == ESP_OK) {
                snapshot.error = err;
            }
        }
    }
    return snapshot;
}

esp_err_t app_config_set_runtime_ready(app_config_handle_t handle, bool ready)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(handle);
    handle->runtime_ready = ready;
    handle->booting = false;
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        const app_config_provider_t *provider = &app_config_providers[i];
        provider_state_t *state = &handle->providers[i];
        if (state->error != ESP_OK) {
            continue;
        }
        bool registered = !provider->runtime || ops_registered(&state->ops);
        bool active = provider->available && (!(provider->runtime || provider->restart) || ready) && registered;
        state->state = !provider->available ? CONFIG_UNAVAILABLE : active ? CONFIG_APPLIED : ready && !registered ? CONFIG_SAVED : CONFIG_RESTART;
        if (active) {
            state->active = state->revision;
        }
    }
    unlock(handle);
    return ESP_OK;
}

static bool matches(const app_config_provider_t *provider, const char *groups, const char *fields)
{
    if (!groups && !fields) {
        return true;
    }
    if (groups && (csv_has(groups, provider->group) || csv_has(groups, provider->schema->id))) {
        return true;
    }
    for (size_t i = 0; fields && i < provider->schema->field_count; ++i) {
        if (csv_has(fields, provider->schema->fields[i].name)) {
            return true;
        }
    }
    return false;
}

static esp_err_t add_metadata(app_config_handle_t handle, cJSON *root, uint32_t selected)
{
    cJSON *meta = cJSON_AddObjectToObject(root, "_meta");
    cJSON *providers = meta ? cJSON_AddArrayToObject(meta, "providers") : NULL;
    if (!providers || (handle->busy && (selected & handle->operation_components) &&
                       !cJSON_AddNumberToObject(meta, "pending_operation_id", handle->operation))) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        const app_config_provider_t *provider = &app_config_providers[i];
        if (!(selected & (1U << i))) {
            continue;
        }
        provider_state_t state = provider_snapshot_locked(&handle->providers[i]);
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(providers, item)) {
            cJSON_Delete(item);
            return ESP_ERR_NO_MEM;
        }
        if (!cJSON_AddStringToObject(item, "id", provider->schema->id) ||
                !cJSON_AddStringToObject(item, "group", provider->group) ||
                !cJSON_AddBoolToObject(item, "available", provider->available) ||
                !cJSON_AddStringToObject(item, "apply_mode", provider->restart ? "restart" : "runtime") ||
                !cJSON_AddNumberToObject(item, "revision", state.revision) ||
                !cJSON_AddNumberToObject(item, "active_revision", state.active) ||
                !cJSON_AddStringToObject(item, "state", state_names[state.state]) ||
                !cJSON_AddStringToObject(item, "error", state.error == ESP_OK ? "" : esp_err_to_name(state.error))) {
            return ESP_ERR_NO_MEM;
        }
        cJSON *names = cJSON_AddArrayToObject(item, "fields");
        if (!names) {
            return ESP_ERR_NO_MEM;
        }
        for (size_t j = 0; j < provider->schema->field_count; ++j) {
            cJSON *name = cJSON_CreateString(provider->schema->fields[j].name);
            if (!name || !cJSON_AddItemToArray(names, name)) {
                cJSON_Delete(name);
                return ESP_ERR_NO_MEM;
            }
        }
    }
    return ESP_OK;
}

esp_err_t app_config_get_json(app_config_handle_t handle, const char *groups, const char *fields, cJSON **out)
{
    if (!handle || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    uint32_t selected = 0;
    lock(handle);
    for (size_t i = 0; err == ESP_OK && i < app_config_provider_count; ++i) {
        const app_config_provider_t *provider = &app_config_providers[i];
        if (!matches(provider, groups, fields)) {
            continue;
        }
        selected |= 1U << i;
        void *value = malloc(provider->schema->size);
        if (!value) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        uint32_t revision;
        err = load_value(handle, i, value, &revision);
        if (err != ESP_OK && err != ESP_ERR_NO_MEM) {
            handle->providers[i].state = CONFIG_FAILED;
            handle->providers[i].error = err;
            err = ESP_OK; // Keep other components and the repair form available.
        }
        if (err == ESP_OK) {
            for (size_t j = 0; j < provider->schema->field_count; ++j) {
                const settings_field_t *field = &provider->schema->fields[j];
                if (fields && !groups && !csv_has(fields, field->name)) {
                    continue;
                }
                const char *text = (char *)value + field->offset;
                if ((field->flags & SETTINGS_SECRET) && text[0]) {
                    text = "********";
                }
                if (!cJSON_AddStringToObject(root, field->name, text)) {
                    err = ESP_ERR_NO_MEM;
                    break;
                }
            }
        }
        free(value);
    }
    if (err == ESP_OK) {
        err = add_metadata(handle, root, selected);
    }
    unlock(handle);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        return err;
    }
    *out = root;
    return ESP_OK;
}

static cJSON *component_patch(const settings_schema_t *schema, const cJSON *patch)
{
    cJSON *result = cJSON_CreateObject();
    if (!result) {
        return NULL;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, patch) {
        if (!settings_schema_find(schema, item->string)) {
            continue;
        }
        cJSON *copy = cJSON_Duplicate(item, false);
        if (!copy || !cJSON_AddItemToObject(result, item->string, copy)) {
            cJSON_Delete(copy);
            cJSON_Delete(result);
            return NULL;
        }
    }
    return result;
}

static bool touches(const settings_schema_t *schema, const cJSON *patch)
{
    for (size_t i = 0; i < schema->field_count; ++i) {
        if (cJSON_HasObjectItem(patch, schema->fields[i].name)) {
            return true;
        }
    }
    return false;
}

static bool patch_repairs(app_config_handle_t handle, const settings_schema_t *schema, const cJSON *patch)
{
    char *record = NULL;
    esp_err_t stored = settings_store_read_record(handle->store, schema->record_key, &record);
    free(record);
    if (stored == ESP_ERR_NOT_FOUND) {
        return false;
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        if (!cJSON_HasObjectItem(patch, schema->fields[i].name)) {
            return false;
        }
    }
    return stored == ESP_OK || stored == ESP_ERR_NVS_TYPE_MISMATCH || stored == ESP_ERR_INVALID_SIZE;
}

static esp_err_t validate_patch(app_config_handle_t handle, cJSON *patch, const char **message)
{
    if (!cJSON_IsObject(patch) || !patch->child) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    const cJSON *item;
    cJSON_ArrayForEach(item, patch) {
        bool known = !strcmp(item->string, "_revisions");
        for (size_t i = 0; !known && i < app_config_provider_count; ++i) {
            known = settings_schema_find(app_config_providers[i].schema, item->string) != NULL;
        }
        if (!known) {
            if (message) {
                *message = "Unknown configuration field";
            } return ESP_ERR_INVALID_ARG;
        }
        for (const cJSON *previous = patch->child; previous != item; previous = previous->next) {
            if (!strcmp(previous->string, item->string)) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    const cJSON *revisions = cJSON_GetObjectItemCaseSensitive(patch, "_revisions");
    if (revisions && !cJSON_IsObject(revisions)) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_ArrayForEach(item, revisions) {
        if (provider_index(item->string) < 0 || !cJSON_IsNumber(item) || item->valuedouble < 0 ||
                item->valuedouble > UINT32_MAX || item->valuedouble != (uint32_t)item->valuedouble) {
            return ESP_ERR_INVALID_ARG;
        }
        for (const cJSON *previous = revisions->child; previous != item; previous = previous->next) {
            if (!strcmp(previous->string, item->string)) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
    size_t touched = 0;
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        const settings_schema_t *schema = app_config_providers[i].schema;
        if (!touches(schema, patch)) {
            continue;
        }
        ++touched;
        void *value = malloc(schema->size);
        cJSON *partial = component_patch(schema, patch);
        if (!value || !partial) {
            free(value);
            cJSON_Delete(partial);
            return ESP_ERR_NO_MEM;
        }
        uint32_t revision;
        err = load_value(handle, i, value, &revision);
        if (err != ESP_OK && err != ESP_ERR_NO_MEM && patch_repairs(handle, schema, partial)) {
            err = ESP_OK;
        }
        const cJSON *expected = cJSON_GetObjectItemCaseSensitive(revisions, schema->id);
        if (err == ESP_OK && revisions &&
                (!cJSON_IsNumber(expected) || expected->valuedouble != revision)) {
            if (message) {
                *message = "Configuration changed; reload this component before saving";
            }
            err = ESP_ERR_INVALID_STATE;
        }
        if (err == ESP_OK) {
            err = settings_schema_patch(schema, value, partial, message);
        }
        free(value);
        cJSON_Delete(partial);
        if (err != ESP_OK) {
            return err;
        }
        if (revision == UINT32_MAX) {
            return ESP_ERR_INVALID_STATE;
        }
    }
    return touched ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t apply_component(app_config_handle_t handle, size_t index, const config_job_t *job)
{
    const app_config_provider_t *provider = &app_config_providers[index];
    const settings_schema_t *schema = provider->schema;
    void *previous = calloc(1, schema->size), *next = calloc(1, schema->size);
    cJSON *partial = component_patch(schema, job->patch);
    if (!previous || !next || !partial) {
        free(previous);
        free(next);
        cJSON_Delete(partial);
        return ESP_ERR_NO_MEM;
    }
    uint32_t revision = 0;
    char *old_record = NULL;
    lock(handle);
    esp_err_t err = ESP_OK;
    esp_err_t read_err = settings_store_read_record(handle->store, schema->record_key, &old_record);
    if (read_err != ESP_OK && read_err != ESP_ERR_NOT_FOUND &&
            read_err != ESP_ERR_NVS_TYPE_MISMATCH && read_err != ESP_ERR_INVALID_SIZE) {
        unlock(handle);
        err = read_err;
        goto cleanup;
    }
    err = load_value(handle, index, previous, &revision);
    esp_err_t load_err = err;
    bool repairing = err != ESP_OK;
    if (repairing && err != ESP_ERR_NO_MEM && patch_repairs(handle, schema, partial)) {
        err = ESP_OK;
    }
    bool had_error = provider_snapshot_locked(&handle->providers[index]).error != ESP_OK;
    unlock(handle);
    if (err != ESP_OK) {
        goto cleanup;
    }
    memcpy(next, previous, schema->size);
    err = settings_schema_patch(schema, next, partial, NULL);
    if (err != ESP_OK) {
        goto cleanup;
    }
    bool changed = repairing || memcmp(previous, next, schema->size) != 0;
    if (!changed && !had_error) {
        goto cleanup;
    }
    lock(handle);
    bool runtime_ready = handle->runtime_ready;
    handle->providers[index].state = CONFIG_APPLYING;
    app_config_ops_t ops = handle->providers[index].ops;
    void *ctx = handle->providers[index].ctx;
    unlock(handle);
    bool two_phase = ops.prepare != NULL;
    bool registered = ops_registered(&ops);
    // Transactional providers prepare a replacement without needing a valid previous configuration.
    bool hot = registered && (!repairing || two_phase) && provider->available && !provider->restart &&
               (!provider->runtime || runtime_ready);
    void *tx = NULL;
    if (hot && two_phase) {
        err = ops.prepare(next, previous, &tx, ctx);
        if (err != ESP_OK) {
            goto cleanup;
        }
    } else if (hot) {
        err = ops.apply(next, previous, ctx);
        if (err == ESP_ERR_NOT_SUPPORTED) {
            hot = false;
            registered = false;
            err = ESP_OK;
        } else if (err != ESP_OK) {
            esp_err_t restored = ops.apply(previous, next, ctx);
            if (restored != ESP_OK && handle->options.on_inconsistent) {
                handle->options.on_inconsistent(schema->id, handle->options.ctx);
            }
            goto cleanup;
        }
    }
    lock(handle);
    // Keep readers on the previous revision (or original load error during repair) until commit/rollback finishes.
    if (hot && two_phase) {
        handle->providers[index].pending_previous = repairing ? NULL : previous;
        handle->providers[index].pending_load_err = repairing ? load_err : ESP_OK;
    }
    err = changed ? settings_schema_save(handle->store, schema, next, revision + 1) : ESP_OK;
    bool saved = changed && (err == ESP_OK);
    esp_err_t finished = ESP_OK;
    if (hot && two_phase) {
        // Release the manager mutex before entering provider finish callbacks.
        unlock(handle);
        finished = ops.finish(tx, err == ESP_OK, next, previous, ctx);
        tx = NULL;
        lock(handle);
        if (err == ESP_OK) {
            err = finished;
        }
    }
    if (err == ESP_OK) {
        handle->providers[index].pending_previous = NULL;
        handle->providers[index].pending_load_err = ESP_OK;
        handle->providers[index].revision = revision + (changed ? 1 : 0);
        if (hot) {
            handle->providers[index].active = handle->providers[index].revision;
        }
        handle->providers[index].state = !provider->available ? CONFIG_UNAVAILABLE : hot ? CONFIG_APPLIED : runtime_ready && !registered ? CONFIG_SAVED : CONFIG_RESTART;
        handle->providers[index].error = ESP_OK;
    }
    unlock(handle);
    if (err == ESP_OK) {
        goto cleanup;
    }
    if (hot && !two_phase) {
        if (ops.apply(previous, next, ctx) != ESP_OK && handle->options.on_inconsistent) {
            handle->options.on_inconsistent(schema->id, handle->options.ctx);
        }
    } else if (hot && two_phase && finished != ESP_OK && handle->options.on_inconsistent) {
        handle->options.on_inconsistent(schema->id, handle->options.ctx);
    }
    // Roll back persisted state when save succeeded, including repairs whose finish() failed.
    lock(handle);
    esp_err_t restored = ESP_OK;
    if (changed && (!repairing || saved)) {
        restored = old_record ? settings_store_write_record(handle->store, schema->record_key, old_record) :
                   (repairing ? ESP_FAIL : settings_store_erase_record(handle->store, schema->record_key));
    }
    handle->providers[index].pending_previous = NULL;
    handle->providers[index].pending_load_err = ESP_OK;
    unlock(handle);
    if (restored != ESP_OK && handle->options.on_inconsistent) {
        handle->options.on_inconsistent(schema->id, handle->options.ctx);
    }
cleanup:
    if (err != ESP_OK) {
        lock(handle);
        handle->providers[index].state = CONFIG_FAILED;
        handle->providers[index].error = err;
        unlock(handle);
    }
    free(old_record); free(previous); free(next); cJSON_Delete(partial);
    return err;
}

static void config_worker(void *arg)
{
    config_job_t *job = arg;
    app_config_handle_t handle = job->owner;
    vTaskDelay(pdMS_TO_TICKS(CONFIG_JOB_DELAY_MS));
    esp_err_t err = ESP_OK;
    for (size_t i = 0; err == ESP_OK && i < app_config_provider_count; ++i) {
        if (touches(app_config_providers[i].schema, job->patch)) {
            err = apply_component(handle, i, job);
        }
    }
    cJSON_Delete(job->patch);
    free(job);
    lock(handle);
    handle->operation_error = err;
    snprintf(handle->message, sizeof(handle->message), "%s", err == ESP_OK ? "" : esp_err_to_name(err));
    handle->busy = false;
    unlock(handle);
    // Final access to the owner. Delete may now release it; task teardown uses no owner data.
    atomic_store(&handle->exited, true);
    claw_task_delete(NULL);
}

esp_err_t app_config_submit(app_config_handle_t handle, cJSON *patch, uint32_t *operation, const char **message)
{
    if (!handle || !operation) {
        return ESP_ERR_INVALID_ARG;
    }
    if (message) {
        *message = NULL;
    }
    lock(handle);
    esp_err_t err = handle->busy || handle->booting || !atomic_load(&handle->exited) ||
                    atomic_load(&handle->stopping) ? ESP_ERR_INVALID_STATE : validate_patch(handle, patch, message);
    config_job_t *job = err == ESP_OK ? calloc(1, sizeof(*job)) : NULL;
    if (err == ESP_OK && !job) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        job->owner = handle;
        job->id = handle->operation + 1;
        if (!job->id) {
            job->id = 1;
        }
        job->patch = patch;
        const claw_task_config_t task = {.name = "config_apply", .stack_size = CONFIG_TASK_STACK, .priority = 4,
                                         .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                        };
        atomic_store(&handle->exited, false);
        if (claw_task_create(&task, config_worker, job, NULL) != pdPASS) {
            atomic_store(&handle->exited, true);
            err = ESP_ERR_NO_MEM;
        } else {
            handle->operation = job->id;
            handle->operation_components = 0;
            for (size_t i = 0; i < app_config_provider_count; ++i) {
                if (touches(app_config_providers[i].schema, patch)) {
                    handle->operation_components |= 1U << i;
                }
            }
            handle->busy = true;
            handle->operation_error = ESP_OK;
            handle->message[0] = '\0';
            *operation = job->id;
        }
    }
    if (err != ESP_OK) {
        free(job);
    }
    unlock(handle);
    return err;
}

esp_err_t app_config_operation_json(app_config_handle_t handle, uint32_t operation, cJSON **out)
{
    if (!handle || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    lock(handle);
    if (operation && operation != handle->operation) {
        unlock(handle);
        return ESP_ERR_NOT_FOUND;
    }
    cJSON *root = cJSON_CreateObject();
    esp_err_t err = root && cJSON_AddNumberToObject(root, "operation_id", handle->operation) &&
                    cJSON_AddBoolToObject(root, "done", !handle->busy) &&
                    cJSON_AddBoolToObject(root, "ok", handle->operation_error == ESP_OK) &&
                    cJSON_AddStringToObject(root, "error", handle->message) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = add_metadata(handle, root, handle->operation_components);
    }
    unlock(handle);
    if (err != ESP_OK) {
        cJSON_Delete(root);
        return err;
    }
    *out = root;
    return ESP_OK;
}

esp_err_t app_config_operation_result(app_config_handle_t handle, uint32_t operation, bool *done, esp_err_t *result)
{
    if (!handle || !operation || !done || !result) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(handle);
    esp_err_t err = operation == handle->operation ? ESP_OK : ESP_ERR_NOT_FOUND;
    if (err == ESP_OK) {
        *done = !handle->busy;
        *result = handle->operation_error;
    }
    unlock(handle);
    return err;
}

esp_err_t app_config_create(const app_config_options_t *options, app_config_handle_t *out)
{
    if (!options || !out || app_config_provider_count > CONFIG_PROVIDER_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    app_config_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        return ESP_ERR_NO_MEM;
    }
    handle->options = *options;
    atomic_init(&handle->stopping, false); atomic_init(&handle->exited, true);
    handle->booting = true;
    esp_err_t err = settings_store_create(&(settings_store_config_t) {
        .namespace_name = "app"
    }, &handle->store);
    handle->mutex = xSemaphoreCreateMutex();
    if (err == ESP_OK && !handle->mutex) {
        err = ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; err == ESP_OK && i < app_config_provider_count; ++i) {
        const app_config_provider_t *provider = &app_config_providers[i];
        void *value = malloc(provider->schema->size);
        if (!value) {
            err = ESP_ERR_NO_MEM;
            break;
        }
        esp_err_t loaded = load_value(handle, i, value, &handle->providers[i].revision);
        free(value);
        handle->providers[i].error = loaded;
        handle->providers[i].state = loaded == ESP_OK ? CONFIG_SAVED : CONFIG_FAILED;
    }
    if (err != ESP_OK) {
        if (handle->mutex) {
            vSemaphoreDelete(handle->mutex);
        }
        if (handle->store) {
            (void)settings_store_delete(handle->store);
        }
        free(handle);
        return err;
    }
    *out = handle;
    return ESP_OK;
}

esp_err_t app_config_delete(app_config_handle_t handle, uint32_t timeout_ms)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(handle);
    atomic_store(&handle->stopping, true);
    unlock(handle);
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (!atomic_load(&handle->exited)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(CONFIG_DELETE_POLL_MS));
    }
    vSemaphoreDelete(handle->mutex);
    (void)settings_store_delete(handle->store);
    free(handle);
    return ESP_OK;
}
