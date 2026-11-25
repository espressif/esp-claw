/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "settings_schema.h"
#include "claw_json.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#define SETTINGS_RECORD_VERSION 1
#define SETTINGS_SECRET_PLACEHOLDER "********"
const settings_field_t *settings_schema_find(const settings_schema_t *schema, const char *name)
{
    if (!schema || !name) {
        return NULL;
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        if (!strcmp(name, schema->fields[i].name)) {
            return &schema->fields[i];
        }
    }
    return NULL;
}

static bool choice_matches(const char *choices, const char *text)
{
    if (!text[0]) {
        return true;
    }
    size_t length = strlen(text);
    while (choices && *choices) {
        const char *end = strchr(choices, '|');
        size_t size = end ? (size_t)(end - choices) : strlen(choices);
        if (size == length && !memcmp(choices, text, size)) {
            return true;
        }
        choices = end ? end + 1 : NULL;
    }
    return false;
}

esp_err_t settings_schema_validate(const settings_schema_t *schema, const void *config, const char **message)
{
    if (!schema || !config) {
        return ESP_ERR_INVALID_ARG;
    }
    if (message) {
        *message = NULL;
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        const settings_field_t *field = &schema->fields[i];
        const char *text = (const char *)config + field->offset;
        bool valid = strnlen(text, field->size) < field->size;
        if (valid && field->type == SETTINGS_BOOL) {
            valid = !strcmp(text, "true") || !strcmp(text, "false");
        }
        if (valid && field->choices) {
            valid = choice_matches(field->choices, text);
        }
        if (valid && field->type == SETTINGS_UINT) {
            char *end;
            errno = 0;
            unsigned long value = strtoul(text, &end, 10);
            valid = text[0] >= '0' && text[0] <= '9' && !*end && !errno &&
                    value >= field->minimum && value <= field->maximum;
        }
        if (!valid) {
            if (message) {
                *message = field->name;
            } return ESP_ERR_INVALID_ARG;
        }
    }
    return schema->validate ? schema->validate(config, message) : ESP_OK;
}

esp_err_t settings_schema_patch(const settings_schema_t *schema, void *config, const cJSON *patch, const char **message)
{
    if (!schema || !config || !cJSON_IsObject(patch)) {
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, patch) {
        const settings_field_t *field = settings_schema_find(schema, item->string);
        if (!field || !cJSON_IsString(item) || strlen(item->valuestring) >= field->size ||
                ((field->flags & SETTINGS_SECRET) && !strcmp(item->valuestring, SETTINGS_SECRET_PLACEHOLDER))) {
            if (message) {
                *message = field ? field->name : "Unknown configuration field";
            }
            return ESP_ERR_INVALID_ARG;
        }
        for (const cJSON *previous = patch->child; previous != item; previous = previous->next) {
            if (!strcmp(previous->string, item->string)) {
                return ESP_ERR_INVALID_ARG;
            }
        }
        strcpy((char *)config + field->offset, item->valuestring);
    }
    return settings_schema_validate(schema, config, message);
}

esp_err_t settings_schema_json(const settings_schema_t *schema, const void *config, cJSON *out, bool secrets)
{
    if (!schema || !config || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    for (size_t i = 0; i < schema->field_count; ++i) {
        const settings_field_t *field = &schema->fields[i];
        const char *text = (const char *)config + field->offset;
        if (!secrets && (field->flags & SETTINGS_SECRET) && text[0]) {
            text = SETTINGS_SECRET_PLACEHOLDER;
        }
        if (!cJSON_AddStringToObject(out, field->name, text)) {
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

esp_err_t settings_schema_load(settings_store_handle_t store, const settings_schema_t *schema, void *out, uint32_t *revision)
{
    if (!store || !schema || !out || !revision) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, schema->size);
    for (size_t i = 0; i < schema->field_count; ++i) {
        strlcpy((char *)out + schema->fields[i].offset, schema->fields[i].fallback, schema->fields[i].size);
    }
    *revision = 0;
    char *record = NULL;
    esp_err_t err = settings_store_read_record(store, schema->record_key, &record);
    if (err == ESP_ERR_NOT_FOUND) {
        esp_err_t first_error = ESP_OK;
        for (size_t i = 0; i < schema->field_count; ++i) {
            const settings_field_t *field = &schema->fields[i];
            err = settings_store_get_string(store, field->legacy_key, (char *)out + field->offset, field->size, field->fallback);
            if (err != ESP_OK) {
                if (first_error == ESP_OK) {
                    first_error = err;
                }
                strlcpy((char *)out + field->offset, (field->flags & SETTINGS_SECRET) ? "********" : field->fallback, field->size);
            }
        }
        return first_error; // Preserve legacy values for repair; validate on mutation.
    }
    if (err != ESP_OK) {
        return err;
    }
    cJSON *root = claw_json_parse_bounded(record, strlen(record), 4096);
    free(record);
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    const cJSON *rev = cJSON_GetObjectItemCaseSensitive(root, "revision");
    const cJSON *values = cJSON_GetObjectItemCaseSensitive(root, "values");
    if (!cJSON_IsNumber(version) || version->valuedouble != SETTINGS_RECORD_VERSION ||
            !cJSON_IsNumber(rev) || rev->valuedouble < 1 || rev->valuedouble > UINT32_MAX ||
            rev->valuedouble != (uint32_t)rev->valuedouble || !cJSON_IsObject(values)) {
        err = ESP_ERR_INVALID_STATE;
    } else {
        for (size_t i = 0; i < schema->field_count; ++i) {
            const settings_field_t *field = &schema->fields[i];
            const cJSON *value = cJSON_GetObjectItemCaseSensitive(values, field->name);
            const char *text = value ? cJSON_GetStringValue(value) : field->fallback;
            if (!text || strlen(text) >= field->size) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            strcpy((char *)out + field->offset, text);
        }
        if (err == ESP_OK) {
            *revision = (uint32_t)rev->valuedouble;
        }
    }
    cJSON_Delete(root);
    return err;
}

esp_err_t settings_schema_save(settings_store_handle_t store, const settings_schema_t *schema, const void *config, uint32_t revision)
{
    if (!revision) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *root = cJSON_CreateObject();
    cJSON *values = root ? cJSON_AddObjectToObject(root, "values") : NULL;
    esp_err_t err = values && cJSON_AddNumberToObject(root, "version", SETTINGS_RECORD_VERSION) &&
                    cJSON_AddNumberToObject(root, "revision", revision) ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = settings_schema_json(schema, config, values, true);
    }
    char *record = err == ESP_OK ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (err == ESP_OK) {
        err = record ? settings_store_write_record(store, schema->record_key, record) : ESP_ERR_NO_MEM;
    }
    free(record);
    return err;
}
