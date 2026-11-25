/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_config_priv.h"
#include "llm_settings.h"
#include "web_search_settings.h"
#include <stdatomic.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "claw_task.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

#define CONFIG_PROVIDER_LIMIT 16
#define CONFIG_TASK_STACK 6144
#define CONFIG_JOB_DELAY_MS 150
#define CONFIG_DELETE_POLL_MS 10
typedef enum { CONFIG_APPLIED, CONFIG_APPLYING, CONFIG_SAVED, CONFIG_RESTART, CONFIG_FAILED, CONFIG_UNAVAILABLE } config_state_t;
typedef struct {
    uint32_t revision, active;
    config_state_t state;
    esp_err_t error;
    app_config_apply_fn apply;
    void *apply_ctx;
} provider_state_t;
typedef struct {
    app_config_handle_t owner;
    cJSON *patch;
    uint32_t id;
    bool migration;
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

static esp_err_t channel_mask(const char *selection, unsigned *mask)
{
    if (!selection || !mask || strlen(selection) >= APP_CONFIG_STR_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *start = selection, *end = selection + strlen(selection);
    while (start < end && isspace((unsigned char) * start)) {
        ++start;
    }
    while (end > start && isspace((unsigned char)end[-1])) {
        --end;
    }
    *mask = 0;
    if (start == end) {
        *mask = 15;
        return ESP_OK;
    }
    if (((size_t)(end - start) == 4 && !memcmp(start, "none", 4)) ||
            ((size_t)(end - start) == 8 && !memcmp(start, "__none__", 8))) {
        return ESP_OK;
    }
    const char *channels[] = {"telegram", "qq", "feishu", "wechat"};
    while (start < end) {
        const char *comma = memchr(start, ',', end - start);
        const char *limit = comma ? comma : end;
        while (start < limit && isspace((unsigned char) * start)) {
            ++start;
        }
        const char *trim = limit;
        while (trim > start && isspace((unsigned char)trim[-1])) {
            --trim;
        }
        unsigned bit = 0;
        for (size_t i = 0; i < 4; ++i) {
            if ((size_t)(trim - start) == strlen(channels[i]) && !memcmp(start, channels[i], trim - start)) {
                bit = 1U << i;
            }
        }
        if (!bit || (*mask & bit) || (comma && comma + 1 == end)) {
            return ESP_ERR_INVALID_ARG;
        }
        *mask |= bit;
        start = comma ? comma + 1 : end;
    }
    return ESP_OK;
}

static esp_err_t load_value(app_config_handle_t handle, size_t index, void *out, uint32_t *revision)
{
    const settings_schema_t *schema = app_config_providers[index].schema;
    esp_err_t err = settings_schema_load(handle->store, schema, out, revision);
    esp_err_t loaded_error = err;
    if (*revision || (err != ESP_OK && err != ESP_ERR_NVS_TYPE_MISMATCH && err != ESP_ERR_NVS_INVALID_LENGTH)) {
        return err;
    }
    if (!strncmp(schema->id, "im.", 3)) {
        char *selection = calloc(1, APP_CONFIG_STR_LEN);
        if (!selection) {
            return ESP_ERR_NO_MEM;
        }
        err = settings_store_get_string(handle->store, "en_channels", selection, APP_CONFIG_STR_LEN, "");
        if (err == ESP_OK) {
            const settings_field_t *flag = &schema->fields[schema->field_count - 1];
            unsigned mask;
            err = channel_mask(selection, &mask);
            const char *channels[] = {"telegram", "qq", "feishu", "wechat"};
            for (size_t i = 0; err == ESP_OK && i < 4; ++i) {
                if (!strcmp(schema->id + 3, channels[i])) {
                    strcpy((char *)out + flag->offset, (mask & (1U << i)) ? "true" : "false");
                }
            }
        }
        free(selection);
    } else if (!strcmp(schema->id, "llm")) {
        llm_settings_t *llm = out;
        if (!strcmp(llm->llm_backend_type, "anthropic_compatible") &&
                (!llm->llm_auth_type[0] || !strcmp(llm->llm_auth_type, "none"))) {
            strcpy(llm->llm_auth_type, "api-key");
        }
    } else if (!strcmp(schema->id, "web_search")) {
        web_search_settings_t *search = out;
        bool selected = false;
        err = settings_store_has_key(handle->store, "search_provider", &selected);
        if (err == ESP_OK && !selected && !search->search_tavily_key[0] && search->search_brave_key[0]) {
            strcpy(search->search_provider, "brave");
        }
    }
    return loaded_error != ESP_OK ? loaded_error : err;
}

esp_err_t app_config_get_format(app_config_handle_t handle, char *out, size_t size)
{
    if (!handle || !out || size < 8) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = settings_store_get_string(handle->store, "cfg_ver", out, size, "");
    if (err == ESP_ERR_NVS_TYPE_MISMATCH || err == ESP_ERR_NVS_INVALID_LENGTH) {
        strcpy(out, "invalid");
        return ESP_OK;
    }
    return err;
}

static esp_err_t initialize_format(app_config_handle_t handle)
{
    char format[8];
    esp_err_t err = app_config_get_format(handle, format, sizeof(format));
    if (err != ESP_OK || format[0]) {
        return err;
    }
    bool existing = false;
    for (size_t i = 0; !existing && i < app_config_provider_count; ++i) {
        const settings_schema_t *schema = app_config_providers[i].schema;
        for (size_t j = 0; !existing && j < schema->field_count; ++j) {
            err = settings_store_has_key(handle->store, schema->fields[j].legacy_key, &existing);
            if (err != ESP_OK) {
                return err;
            }
        }
        char *record = NULL;
        err = settings_store_read_record(handle->store, schema->record_key, &record);
        free(record);
        if (err == ESP_OK) {
            existing = true;
        } else if (err != ESP_ERR_NOT_FOUND) {
            return err;
        }
    }
    const char *old_keys[] = {"en_channels", "en_cap_groups", "vis_cap_groups"};
    for (size_t i = 0; !existing && i < sizeof(old_keys) / sizeof(old_keys[0]); ++i) {
        err = settings_store_has_key(handle->store, old_keys[i], &existing);
        if (err != ESP_OK) {
            return err;
        }
    }
    return existing ? ESP_OK : settings_store_set_string(handle->store, "cfg_ver", APP_CONFIG_RUNTIME_FORMAT);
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

esp_err_t app_config_bind(app_config_handle_t handle, const char *component, app_config_apply_fn apply, void *ctx)
{
    int index = provider_index(component);
    if (!handle || index < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(handle);
    handle->providers[index].apply = apply;
    handle->providers[index].apply_ctx = ctx;
    unlock(handle);
    return ESP_OK;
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
        bool registered = !provider->runtime || state->apply;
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
    if (!providers) {
        return ESP_ERR_NO_MEM;
    }
    for (size_t i = 0; i < app_config_provider_count; ++i) {
        const app_config_provider_t *provider = &app_config_providers[i];
        if (!(selected & (1U << i))) {
            continue;
        }
        const provider_state_t *state = &handle->providers[i];
        cJSON *item = cJSON_CreateObject();
        if (!item || !cJSON_AddItemToArray(providers, item)) {
            cJSON_Delete(item);
            return ESP_ERR_NO_MEM;
        }
        if (!cJSON_AddStringToObject(item, "id", provider->schema->id) ||
                !cJSON_AddStringToObject(item, "group", provider->group) ||
                !cJSON_AddBoolToObject(item, "available", provider->available) ||
                !cJSON_AddStringToObject(item, "apply_mode", provider->restart ? "restart" : "runtime") ||
                !cJSON_AddNumberToObject(item, "revision", state->revision) ||
                !cJSON_AddNumberToObject(item, "active_revision", state->active) ||
                !cJSON_AddStringToObject(item, "state", state_names[state->state]) ||
                !cJSON_AddStringToObject(item, "error", state->error == ESP_OK ? "" : esp_err_to_name(state->error))) {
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
    if (err == ESP_OK && (!groups || csv_has(groups, "services"))) {
        char format[8];
        err = app_config_get_format(handle, format, sizeof(format));
        if (err == ESP_OK && !cJSON_AddStringToObject(root, "runtime_format", format)) {
            err = ESP_ERR_NO_MEM;
        }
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
    const char *force = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(patch, "_apply"));
    if (force && !strcmp(force, schema->id)) {
        return true;
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        if (cJSON_HasObjectItem(patch, schema->fields[i].name)) {
            return true;
        }
    }
    return false;
}

static esp_err_t normalize_channels(cJSON *patch)
{
    cJSON *selection = cJSON_GetObjectItemCaseSensitive(patch, "enabled_channels");
    if (!selection) {
        return ESP_OK;
    }
    if (!cJSON_IsString(selection)) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned seen;
    esp_err_t err = channel_mask(selection->valuestring, &seen);
    if (err != ESP_OK) {
        return err;
    }
    const char *flags[] = {"telegram_enabled", "qq_enabled", "feishu_enabled", "wechat_enabled"};
    for (size_t i = 0; i < 4; ++i) {
        if (cJSON_HasObjectItem(patch, flags[i])) {
            return ESP_ERR_INVALID_ARG;
        }
        if (!cJSON_AddStringToObject(patch, flags[i], (seen & (1U << i)) ? "true" : "false")) {
            return ESP_ERR_NO_MEM;
        }
    }
    cJSON_DeleteItemFromObjectCaseSensitive(patch, "enabled_channels");
    return ESP_OK;
}

static bool patch_repairs(app_config_handle_t handle, const settings_schema_t *schema, const cJSON *patch)
{
    char *record = NULL;
    esp_err_t stored = settings_store_read_record(handle->store, schema->record_key, &record);
    free(record);
    if (stored != ESP_ERR_NOT_FOUND) {
        for (size_t i = 0; i < schema->field_count; ++i) {
            if (!cJSON_HasObjectItem(patch, schema->fields[i].name)) {
                return false;
            }
        }
        return stored == ESP_OK || stored == ESP_ERR_NVS_TYPE_MISMATCH || stored == ESP_ERR_INVALID_SIZE;
    }
    size_t scratch_size = schema->size > APP_CONFIG_STR_LEN ? schema->size : APP_CONFIG_STR_LEN;
    void *scratch = malloc(scratch_size);
    if (!scratch) {
        return false;
    }
    bool valid = true;
    if (!strncmp(schema->id, "im.", 3)) {
        unsigned mask;
        esp_err_t err = settings_store_get_string(handle->store, "en_channels", scratch, scratch_size, "");
        if (err == ESP_OK) {
            err = channel_mask(scratch, &mask);
        }
        if (err != ESP_OK && !cJSON_HasObjectItem(patch, schema->fields[schema->field_count - 1].name)) {
            valid = false;
        }
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        const settings_field_t *field = &schema->fields[i];
        esp_err_t err = settings_store_get_string(handle->store, field->legacy_key, (char *)scratch + field->offset, field->size, field->fallback);
        if (err != ESP_OK && (!cJSON_HasObjectItem(patch, field->name) ||
                              (err != ESP_ERR_NVS_TYPE_MISMATCH && err != ESP_ERR_NVS_INVALID_LENGTH))) {
            valid = false;
            break;
        }
    }
    free(scratch);
    return valid;
}

static esp_err_t validate_patch(app_config_handle_t handle, cJSON *patch, const char **message)
{
    if (!cJSON_IsObject(patch) || !patch->child) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = normalize_channels(patch);
    if (err != ESP_OK) {
        return err;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, patch) {
        bool known = !strcmp(item->string, "_revisions") || !strcmp(item->string, "_apply") || !strcmp(item->string, "runtime_format");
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
    const cJSON *force = cJSON_GetObjectItemCaseSensitive(patch, "_apply");
    if (force && (!cJSON_IsString(force) || provider_index(force->valuestring) < 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *format = cJSON_GetObjectItemCaseSensitive(patch, "runtime_format");
    if (format && (!cJSON_IsString(format) || strcmp(format->valuestring, APP_CONFIG_RUNTIME_FORMAT))) {
        return ESP_ERR_INVALID_ARG;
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
    return touched || format ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t apply_component(app_config_handle_t handle, size_t index, const config_job_t *job)
{
    const app_config_provider_t *provider = &app_config_providers[index];
    const settings_schema_t *schema = provider->schema;
    void *previous = malloc(schema->size), *next = malloc(schema->size);
    cJSON *partial = component_patch(schema, job->patch);
    if (!previous || !next || !partial) {
        free(previous);
        free(next);
        cJSON_Delete(partial);
        return ESP_ERR_NO_MEM;
    }
    uint32_t revision;
    char *old_record = NULL;
    lock(handle);
    esp_err_t err = settings_store_read_record(handle->store, schema->record_key, &old_record);
    if (err != ESP_OK && err != ESP_ERR_NOT_FOUND) {
        unlock(handle);
        goto cleanup;
    }
    err = load_value(handle, index, previous, &revision);
    bool repairing = err != ESP_OK;
    if (repairing && err != ESP_ERR_NO_MEM && patch_repairs(handle, schema, partial)) {
        err = ESP_OK;
    }
    bool had_error = handle->providers[index].error != ESP_OK;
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
    if (!changed && !cJSON_HasObjectItem(job->patch, "_apply") && !had_error) {
        goto cleanup;
    }
    lock(handle);
    bool runtime_ready = handle->runtime_ready;
    handle->providers[index].state = CONFIG_APPLYING;
    app_config_apply_fn apply = handle->providers[index].apply;
    void *apply_ctx = handle->providers[index].apply_ctx;
    unlock(handle);
    bool registered = apply != NULL;
    bool hot = registered && !repairing && !job->migration && provider->available && !provider->restart &&
               (!provider->runtime || runtime_ready);
    if (hot) {
        err = apply(next, previous, apply_ctx);
        if (err == ESP_ERR_NOT_SUPPORTED) {
            hot = false;
            registered = false;
            err = ESP_OK;
        } else if (err != ESP_OK) {
            esp_err_t restored = apply(previous, next, apply_ctx);
            if (restored != ESP_OK && handle->options.on_inconsistent) {
                handle->options.on_inconsistent(schema->id, handle->options.ctx);
            }
            goto cleanup;
        }
    }
    lock(handle);
    err = changed ? settings_schema_save(handle->store, schema, next, revision + 1) : ESP_OK;
    if (err == ESP_OK) {
        handle->providers[index].revision = revision + (changed ? 1 : 0);
        if (hot) {
            handle->providers[index].active = handle->providers[index].revision;
        }
        handle->providers[index].state = !provider->available ? CONFIG_UNAVAILABLE : hot ? CONFIG_APPLIED : runtime_ready && !registered ? CONFIG_SAVED : CONFIG_RESTART;
        handle->providers[index].error = ESP_OK;
    }
    unlock(handle);
    if (err != ESP_OK) {
        if (hot) {
            esp_err_t restored = apply(previous, next, apply_ctx);
            if (restored != ESP_OK && handle->options.on_inconsistent) {
                handle->options.on_inconsistent(schema->id, handle->options.ctx);
            }
        }
        // Reinstall the old complete value even if commit failure made durability uncertain.
        lock(handle);
        esp_err_t restored = old_record ? settings_store_write_record(handle->store, schema->record_key, old_record) :
                             settings_store_erase_record(handle->store, schema->record_key);
        unlock(handle);
        if (restored != ESP_OK && handle->options.on_inconsistent) {
            handle->options.on_inconsistent(schema->id, handle->options.ctx);
        }
        goto cleanup;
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
    lock(handle);
    if (err == ESP_OK && job->migration) {
        err = settings_store_set_string(handle->store, "cfg_ver", APP_CONFIG_RUNTIME_FORMAT);
    }
    unlock(handle);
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
        char format[8];
        err = app_config_get_format(handle, format, sizeof(format));
        job->migration = cJSON_HasObjectItem(patch, "runtime_format") && strcmp(format, APP_CONFIG_RUNTIME_FORMAT);
        if (err == ESP_OK) {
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

esp_err_t app_config_load_migration(app_config_handle_t handle, app_config_migration_t *out)
{
    if (!handle || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    esp_err_t err = app_config_get_format(handle, out->runtime_format, sizeof(out->runtime_format));
    if (err == ESP_OK) {
        err = settings_store_has_key(handle->store, "en_cap_groups", &out->enabled_cap_groups_present);
    }
    if (err == ESP_OK) {
        err = settings_store_has_key(handle->store, "vis_cap_groups", &out->llm_visible_cap_groups_present);
    }
    if (err == ESP_OK) {
        err = settings_store_get_string(handle->store, "en_cap_groups", out->enabled_cap_groups, sizeof(out->enabled_cap_groups), "");
    }
    if (err == ESP_OK) {
        err = settings_store_get_string(handle->store, "vis_cap_groups", out->llm_visible_cap_groups, sizeof(out->llm_visible_cap_groups), "");
    }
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
    if (err == ESP_OK) {
        err = initialize_format(handle);
    }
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
