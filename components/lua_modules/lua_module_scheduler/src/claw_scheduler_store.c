/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_scheduler_internal.h"
#include <errno.h>
#include <inttypes.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "nvs.h"

#define SCHEDULER_DOCUMENT_MAX_BYTES (256 * 1024)
#define SCHEDULER_NVS_NAMESPACE "scheduler"
#define SCHEDULER_MAX_TIME_MS INT64_C(253402300799999)
#define SCHEDULER_JSON_MAX_DEPTH 16
#define SCHEDULER_JSON_MAX_TOKENS 8192

static const char *const scheduler_kinds[] = {"once", "interval", "cron"};
static const char *const scheduler_statuses[] = {"scheduled", "paused", "running", "completed", "error", "disabled"};

static cJSON *scheduler_parse_json(const char *text)
{
    if (!text || strlen(text) > SCHEDULER_DOCUMENT_MAX_BYTES) {
        return NULL;
    }
    // Bound parser recursion and node allocation before building a cJSON tree.
    // cJSON strings cannot preserve decoded NUL, so reject it instead of truncating.
    unsigned depth = 0, nodes = 0;
    bool quoted = false;
    for (const char *p = text; *p; ++p) {
        if (quoted && *p == '\\' && p[1]) {
            if (!strncmp(p + 1, "u0000", 5)) {
                return NULL;
            }
            ++p;
        } else if (*p == '"') {
            quoted = !quoted;
        } else if (!quoted) {
            if (*p == '{' || *p == '[') {
                if (++depth > SCHEDULER_JSON_MAX_DEPTH || ++nodes > SCHEDULER_JSON_MAX_TOKENS) {
                    return NULL;
                }
            } else if (*p == '}' || *p == ']') {
                if (!depth) {
                    return NULL;
                } --depth;
            } else if (*p == ',' || *p == ':') {
                if (++nodes > SCHEDULER_JSON_MAX_TOKENS) {
                    return NULL;
                }
            }
        }
    }
    if (quoted || depth) {
        return NULL;
    }
    return cJSON_ParseWithOpts(text, NULL, true);
}

bool claw_scheduler_payload_valid(const char *json)
{
    cJSON *value = scheduler_parse_json(json);
    bool valid = value != NULL;
    cJSON_Delete(value);
    return valid;
}

static bool scheduler_integer(const cJSON *object, const char *name, int64_t min, int64_t max, int64_t *out)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!value) {
        return true;
    }
    if (cJSON_IsNumber(value)) {
        if (!isfinite(value->valuedouble) || value->valuedouble < (double)min || value->valuedouble > (double)max ||
                trunc(value->valuedouble) != value->valuedouble) {
            return false;
        }
        *out = (int64_t)value->valuedouble;
        return true;
    }
    if (!cJSON_IsString(value) || !value->valuestring[0]) {
        return false;
    }
    const char *p = value->valuestring;
    if (*p == '-') {
        ++p;
    }
    if (!*p) {
        return false;
    }
    for (; *p; ++p) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    char *end;
    errno = 0;
    int64_t parsed = strtoll(value->valuestring, &end, 10);
    if (errno || *end || parsed < min || parsed > max) {
        return false;
    }
    *out = parsed;
    return true;
}

static bool scheduler_string(const cJSON *object, const char *name, char *out, size_t capacity)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, name);
    if (!value) {
        return true;
    }
    if (!cJSON_IsString(value) || strlen(value->valuestring) >= capacity) {
        return false;
    }
    strlcpy(out, value->valuestring, capacity);
    return true;
}

static bool scheduler_unique_keys(const cJSON *object)
{
    if (!cJSON_IsObject(object)) {
        return false;
    }
    const cJSON *a, *b;
    cJSON_ArrayForEach(a, object) for (b = a->next; b; b = b->next) {
        if (!strcmp(a->string, b->string)) {
            return false;
        }
    }
    return true;
}

static esp_err_t scheduler_parse_item(const cJSON *object, claw_scheduler_item_t *item)
{
    if (!scheduler_unique_keys(object)) {
        return ESP_ERR_INVALID_ARG;
    }
    static const char *const fields[] = {
        "id", "enabled", "kind", "start_at_ms", "end_at_ms", "interval_ms", "cron_expr", "event_type", "event_key",
        "source_channel", "chat_id", "content_type", "session_policy", "text", "payload_json", "max_runs",
        "status", "next_fire_ms", "last_fire_ms", "last_success_ms", "run_count", "missed_count", "last_error_code",
    };
    const cJSON *field;
    cJSON_ArrayForEach(field, object) {
        bool known = false;
        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
            if (!strcmp(field->string, fields[i])) {
                known = true;
                break;
            }
        }
        if (!known) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    memset(item, 0, sizeof(*item));
    item->enabled = true;
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(object, "enabled");
    if (value && !cJSON_IsBool(value)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (value) {
        item->enabled = cJSON_IsTrue(value);
    }
    value = cJSON_GetObjectItemCaseSensitive(object, "kind");
    if (!cJSON_IsString(value)) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t kind = 0;
    for (; kind < sizeof(scheduler_kinds) / sizeof(scheduler_kinds[0]); ++kind) {
        if (!strcmp(value->valuestring, scheduler_kinds[kind])) {
            break;
        }
    }
    if (kind == sizeof(scheduler_kinds) / sizeof(scheduler_kinds[0])) {
        return ESP_ERR_INVALID_ARG;
    }
    item->kind = (claw_scheduler_item_kind_t)kind;
#define READ_TEXT(field) if (!scheduler_string(object, #field, item->field, sizeof(item->field))) return ESP_ERR_INVALID_SIZE
    READ_TEXT(id); READ_TEXT(cron_expr); READ_TEXT(event_type); READ_TEXT(event_key); READ_TEXT(source_channel);
    READ_TEXT(chat_id); READ_TEXT(content_type); READ_TEXT(session_policy); READ_TEXT(text);
#undef READ_TEXT
    if (!scheduler_integer(object, "start_at_ms", 0, SCHEDULER_MAX_TIME_MS, &item->start_at_ms) ||
            !scheduler_integer(object, "end_at_ms", 0, SCHEDULER_MAX_TIME_MS, &item->end_at_ms) ||
            !scheduler_integer(object, "interval_ms", 0, SCHEDULER_MAX_TIME_MS, &item->interval_ms)) {
        return ESP_ERR_INVALID_ARG;
    }
    int64_t runs = 0;
    if (!scheduler_integer(object, "max_runs", 0, INT_MAX, &runs)) {
        return ESP_ERR_INVALID_ARG;
    }
    item->max_runs = (int)runs;
    value = cJSON_GetObjectItemCaseSensitive(object, "payload_json");
    if (cJSON_IsString(value)) {
        if (strlen(value->valuestring) >= sizeof(item->payload_json)) {
            return ESP_ERR_INVALID_SIZE;
        }
        strlcpy(item->payload_json, value->valuestring, sizeof(item->payload_json));
    } else if (value) {
        char *json = cJSON_PrintUnformatted(value);
        if (!json) {
            return ESP_ERR_NO_MEM;
        }
        size_t length = strlcpy(item->payload_json, json, sizeof(item->payload_json));
        free(json);
        if (length >= sizeof(item->payload_json)) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    claw_scheduler_apply_defaults(item);
    cJSON *payload = scheduler_parse_json(item->payload_json);
    if (!payload) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON_Delete(payload);
    return claw_scheduler_validate_item(item);
}

esp_err_t claw_scheduler_parse_item_json_string(const char *json, claw_scheduler_item_t *item)
{
    if (!item) {
        return ESP_ERR_INVALID_ARG;
    }
    cJSON *root = scheduler_parse_json(json);
    esp_err_t err = root ? scheduler_parse_item(root, item) : ESP_ERR_INVALID_ARG;
    cJSON_Delete(root);
    return err;
}

static bool scheduler_add_int64(cJSON *object, const char *name, int64_t value)
{
    char text[24];
    snprintf(text, sizeof(text), "%" PRId64, value);
    return cJSON_AddStringToObject(object, name, text) != NULL;
}

esp_err_t claw_scheduler_entry_to_json(const claw_scheduler_entry_t *entry, bool include_item, cJSON **out)
{
    if (!entry || !out || entry->status > CLAW_SCHEDULER_STATUS_DISABLED || entry->item.kind > CLAW_SCHEDULER_ITEM_CRON) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return ESP_ERR_NO_MEM;
    }
#define ADD(expr) do { if (!(expr)) { cJSON_Delete(root); return ESP_ERR_NO_MEM; } } while (0)
    ADD(cJSON_AddStringToObject(root, "id", entry->item.id));
    ADD(cJSON_AddStringToObject(root, "status", scheduler_statuses[entry->status]));
    ADD(scheduler_add_int64(root, "next_fire_ms", entry->next_fire_ms));
    ADD(scheduler_add_int64(root, "last_fire_ms", entry->last_fire_ms));
    ADD(scheduler_add_int64(root, "last_success_ms", entry->last_success_ms));
    ADD(cJSON_AddNumberToObject(root, "run_count", entry->run_count));
    ADD(cJSON_AddNumberToObject(root, "missed_count", entry->missed_count));
    ADD(cJSON_AddNumberToObject(root, "last_error_code", entry->last_error_code));
    if (include_item) {
        ADD(cJSON_AddBoolToObject(root, "enabled", entry->item.enabled));
        ADD(cJSON_AddStringToObject(root, "kind", scheduler_kinds[entry->item.kind]));
        ADD(scheduler_add_int64(root, "start_at_ms", entry->item.start_at_ms));
        ADD(scheduler_add_int64(root, "end_at_ms", entry->item.end_at_ms));
        ADD(scheduler_add_int64(root, "interval_ms", entry->item.interval_ms));
#define ADD_TEXT(field) ADD(cJSON_AddStringToObject(root, #field, entry->item.field))
        ADD_TEXT(cron_expr); ADD_TEXT(event_type); ADD_TEXT(event_key); ADD_TEXT(source_channel);
        ADD_TEXT(chat_id); ADD_TEXT(content_type); ADD_TEXT(session_policy); ADD_TEXT(text); ADD_TEXT(payload_json);
#undef ADD_TEXT
        ADD(cJSON_AddNumberToObject(root, "max_runs", entry->item.max_runs));
    }
#undef ADD
    *out = root;
    return ESP_OK;
}

esp_err_t claw_scheduler_build_aux_path(const char *path, const char *suffix, char *out, size_t size)
{
    if (!path || !suffix || !out || !size) {
        return ESP_ERR_INVALID_ARG;
    }
    int length = snprintf(out, size, "%s%s", path, suffix);
    return length >= 0 && (size_t)length < size ? ESP_OK : ESP_ERR_INVALID_SIZE;
}

esp_err_t claw_scheduler_build_state_path(const char *path, char *out, size_t size)
{
    return claw_scheduler_build_aux_path(path, CLAW_SCHEDULER_STATE_KEY_SUFFIX, out, size);
}

static char *scheduler_suffix(const char *path, const char *suffix)
{
    size_t length = strlen(path) + strlen(suffix) + 1;
    char *result = malloc(length);
    if (result) {
        snprintf(result, length, "%s%s", path, suffix);
    }
    return result;
}

static esp_err_t scheduler_read_file(const char *path, char **out)
{
    *out = NULL;
    FILE *file = fopen(path, "rb");
    if (!file) {
        return errno == ENOENT ? ESP_ERR_NOT_FOUND : ESP_FAIL;
    }
    esp_err_t err = ESP_FAIL;
    char *text = NULL;
    if (fseek(file, 0, SEEK_END)) {
        goto done;
    }
    long length = ftell(file);
    if (length < 0 || length > SCHEDULER_DOCUMENT_MAX_BYTES) {
        err = ESP_ERR_INVALID_SIZE;
        goto done;
    }
    if (fseek(file, 0, SEEK_SET)) {
        goto done;
    }
    text = calloc(1, (size_t)length + 1);
    if (!text) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    if (fread(text, 1, length, file) != (size_t)length || memchr(text, 0, length)) {
        goto done;
    }
    *out = text;
    text = NULL;
    err = ESP_OK;
done:
    free(text);
    fclose(file);
    return err;
}

esp_err_t claw_scheduler_load_items(const char *path, claw_scheduler_item_t *items, size_t capacity, size_t *count)
{
    if (!path || !items || !count || capacity > CLAW_SCHEDULER_MAX_ITEMS) {
        return ESP_ERR_INVALID_ARG;
    }
    *count = 0;
    char *text = NULL;
    esp_err_t err = scheduler_read_file(path, &text);
    if (err == ESP_ERR_NOT_FOUND) {
        char *backup = scheduler_suffix(path, ".bak");
        if (!backup) {
            return ESP_ERR_NO_MEM;
        }
        err = scheduler_read_file(backup, &text);
        // A crash between the two FAT renames leaves the previous committed definition here.
        if (err == ESP_OK && rename(backup, path)) {
            err = ESP_FAIL;
        }
        free(backup);
    }
    if (err != ESP_OK) {
        free(text);
        return err;
    }
    cJSON *root = scheduler_parse_json(text);
    free(text);
    if (!cJSON_IsArray(root)) {
        cJSON_Delete(root);
        return ESP_ERR_INVALID_ARG;
    }
    const cJSON *node;
    cJSON_ArrayForEach(node, root) {
        if (*count == capacity) {
            err = ESP_ERR_INVALID_SIZE;
            break;
        }
        err = scheduler_parse_item(node, &items[*count]);
        if (err != ESP_OK) {
            break;
        }
        for (size_t i = 0; i < *count; ++i) {
            if (!strcmp(items[i].id, items[*count].id)) {
                err = ESP_ERR_INVALID_ARG;
                break;
            }
        }
        if (err != ESP_OK) {
            break;
        }
        ++*count;
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t scheduler_write_file(const char *path, const char *text)
{
    if (strlen(text) > SCHEDULER_DOCUMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;
    }
    char *temporary = scheduler_suffix(path, ".new");
    char *backup = scheduler_suffix(path, ".bak");
    char *parent = strdup(path);
    esp_err_t err = ESP_ERR_NO_MEM;
    FILE *file = NULL;
    struct stat info;
    if (!temporary || !backup || !parent) {
        goto done;
    }
    err = ESP_FAIL;
    for (char *p = parent + 1; *p; ++p) {
        if (*p == '/') {
            *p = 0;
            // Existing FATFS mount roots reject mkdir with EINVAL.
            if (stat(parent, &info) &&
                    (errno != ENOENT || (mkdir(parent, 0755) && errno != EEXIST) || stat(parent, &info))) {
                goto done;
            }
            if (!S_ISDIR(info.st_mode)) {
                goto done;
            }
            *p = '/';
        }
    }
    file = fopen(temporary, "wb");
    if (!file) {
        goto done;
    }
    if (fwrite(text, 1, strlen(text), file) != strlen(text) || fflush(file) || fsync(fileno(file))) {
        goto done;
    }
    if (fclose(file)) {
        file = NULL;
        goto done;
    }
    file = NULL;
    bool exists = stat(path, &info) == 0;
    if (!exists && errno != ENOENT) {
        goto done;
    }
    if (exists && !S_ISREG(info.st_mode)) {
        goto done;
    }
    if (exists) {
        if (unlink(backup) && errno != ENOENT) {
            goto done;
        }
        if (rename(path, backup)) {
            goto done;
        }
    }
    if (rename(temporary, path)) {
        if (exists) {
            (void)rename(backup, path);
        }
        goto done;
    }
    if (exists) {
        (void)unlink(backup);
    }
    err = ESP_OK;
done:
    if (file) {
        fclose(file);
    }
    if (err != ESP_OK && temporary) {
        unlink(temporary);
    }
    free(temporary); free(backup); free(parent);
    return err;
}

static cJSON *scheduler_entries_json(const claw_scheduler_entry_t *entries, size_t count, bool definitions)
{
    cJSON *root = cJSON_CreateArray();
    if (!root) {
        return NULL;
    }
    for (size_t i = 0; i < count; ++i) {
        if (entries[i].occupied) {
            cJSON *object = NULL;
            if (claw_scheduler_entry_to_json(&entries[i], definitions, &object) != ESP_OK) {
                cJSON_Delete(root);
                return NULL;
            }
            if (definitions) {
                static const char *const runtime[] = {"status", "next_fire_ms", "last_fire_ms", "last_success_ms", "run_count", "missed_count", "last_error_code"};
                for (size_t j = 0; j < sizeof(runtime) / sizeof(runtime[0]); ++j) {
                    cJSON_DeleteItemFromObject(object, runtime[j]);
                }
            }
            if (!cJSON_AddItemToArray(root, object)) {
                cJSON_Delete(object);
                cJSON_Delete(root);
                return NULL;
            }
        }
    }
    return root;
}

esp_err_t claw_scheduler_save_items(const char *path, const claw_scheduler_entry_t *entries, size_t count)
{
    cJSON *root = scheduler_entries_json(entries, count, true);
    char *text = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = scheduler_write_file(path, text);
    free(text);
    return err;
}

static void scheduler_state_key(const char *path, char key[16])
{
    uint64_t hash = UINT64_C(1469598103934665603);
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        hash ^= *p;
        hash *= UINT64_C(1099511628211);
    }
    snprintf(key, 16, "cs%013" PRIx64, hash & UINT64_C(0x1ffffffffffff));
}

esp_err_t claw_scheduler_save_state(const char *path, const claw_scheduler_entry_t *entries, size_t count)
{
    cJSON *root = scheduler_entries_json(entries, count, false);
    char *text = root ? cJSON_PrintUnformatted(root) : NULL;
    cJSON_Delete(root);
    if (!text) {
        return ESP_ERR_NO_MEM;
    }
    char key[16]; scheduler_state_key(path, key);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(SCHEDULER_NVS_NAMESPACE, NVS_READWRITE, &handle);
    if (err == ESP_OK) {
        err = nvs_set_blob(handle, key, text, strlen(text));
        if (err == ESP_OK) {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
    }
    free(text);
    return err;
}

esp_err_t claw_scheduler_load_state(const char *path, claw_scheduler_entry_t *entries, size_t count)
{
    char key[16]; scheduler_state_key(path, key);
    nvs_handle_t handle;
    esp_err_t err = nvs_open(SCHEDULER_NVS_NAMESPACE, NVS_READONLY, &handle);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : err;
    }
    size_t length = 0;
    char *text = NULL;
    cJSON *root = NULL;
    err = nvs_get_blob(handle, key, NULL, &length);
    if (err != ESP_OK) {
        goto done;
    }
    if (!length || length > SCHEDULER_DOCUMENT_MAX_BYTES) {
        err = ESP_ERR_INVALID_SIZE;
        goto done;
    }
    text = calloc(1, length + 1);
    if (!text) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    err = nvs_get_blob(handle, key, text, &length);
    if (err != ESP_OK) {
        goto done;
    }
    root = memchr(text, 0, length) ? NULL : scheduler_parse_json(text);
    if (!cJSON_IsArray(root)) {
        err = ESP_ERR_INVALID_ARG;
        goto done;
    }
    const cJSON *node;
    cJSON_ArrayForEach(node, root) {
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(node, "id");
        if (!scheduler_unique_keys(node) || !cJSON_IsString(id)) {
            err = ESP_ERR_INVALID_ARG;
            break;
        }
        for (size_t i = 0; i < count; ++i) {
            if (entries[i].occupied && !strcmp(id->valuestring, entries[i].item.id)) {
                const cJSON *status = cJSON_GetObjectItemCaseSensitive(node, "status");
                if (!cJSON_IsString(status)) {
                    err = ESP_ERR_INVALID_ARG;
                    break;
                }
                size_t j = 0;
                for (; j < sizeof(scheduler_statuses) / sizeof(scheduler_statuses[0]); ++j) {
                    if (!strcmp(status->valuestring, scheduler_statuses[j])) {
                        break;
                    }
                }
                if (j == sizeof(scheduler_statuses) / sizeof(scheduler_statuses[0])) {
                    err = ESP_ERR_INVALID_ARG;
                    break;
                }
                entries[i].status = (claw_scheduler_status_t)j;
                int64_t runs = 0, missed = 0, error = 0;
                if (!scheduler_integer(node, "next_fire_ms", -1, SCHEDULER_MAX_TIME_MS, &entries[i].next_fire_ms) ||
                        !scheduler_integer(node, "last_fire_ms", 0, SCHEDULER_MAX_TIME_MS, &entries[i].last_fire_ms) ||
                        !scheduler_integer(node, "last_success_ms", 0, SCHEDULER_MAX_TIME_MS, &entries[i].last_success_ms) ||
                        !scheduler_integer(node, "run_count", 0, INT_MAX, &runs) || !scheduler_integer(node, "missed_count", 0, INT_MAX, &missed) ||
                        !scheduler_integer(node, "last_error_code", INT_MIN, INT_MAX, &error)) {
                    err = ESP_ERR_INVALID_ARG;
                    break;
                }
                entries[i].run_count = (int)runs; entries[i].missed_count = (int)missed; entries[i].last_error_code = (esp_err_t)error;
            }
        }
        if (err != ESP_OK) {
            break;
        }
    }
done:
    free(text);
    cJSON_Delete(root);
    nvs_close(handle);
    return err == ESP_ERR_NVS_NOT_FOUND ? ESP_ERR_NOT_FOUND : err;
}
