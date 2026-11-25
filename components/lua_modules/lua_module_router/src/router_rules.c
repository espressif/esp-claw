/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_internal.h"
#include "claw_json.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool string_field(const cJSON *object, const char *key, size_t max, bool required)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(object, key);
    return v ? cJSON_IsString(v) && strlen(v->valuestring) <= max && (!required || v->valuestring[0]) : !required;
}

static bool bool_field(const cJSON *object, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(object, key);
    return !v || cJSON_IsBool(v);
}

static bool no_legacy_reference(const cJSON *value)
{
    if (cJSON_IsString(value) && strstr(value->valuestring, "{{last.")) {
        return false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, value) if (!no_legacy_reference(item)) {
        return false;
    }
    return true;
}

static bool id_field(const cJSON *input, const char *key)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(input, key);
    return !value || (cJSON_IsString(value) && value->valuestring[0] && strlen(value->valuestring) <= ROUTER_MAX_ARGS_BYTES) ||
           (cJSON_IsNumber(value) && value->valuedouble >= 1 && value->valuedouble <= UINT32_MAX &&
            floor(value->valuedouble) == value->valuedouble);
}

static bool valid_action(const cJSON *a)
{
    static const char *const fields[] = {"type", "input", "fail_open", NULL};
    static const char *const script[] = {"path", "args", "timeout_ms", NULL};
    static const char *const message[] = {"channel", "chat_id", "message", "message_id", "event_type",
                                          "link_url", "link_label", NULL
                                         };
    static const char *const agent[] = {"session_id", "request_id", "text", NULL};
    static const char *const command[] = {"app_id", "command", "payload", "reply", NULL};
    static const char *const emit[] = {"event_id",
                                       "source",
                                       "event_type",
                                       "source_channel",
                                       "target_channel",
                                       "source_endpoint",
                                       "target_endpoint",
                                       "chat_id",
                                       "sender_id",
                                       "message_id",
                                       "correlation_id",
                                       "content_type",
                                       "timestamp_ms",
                                       "session_id",
                                       "request_id",
                                       "session_policy",
                                       "text",
                                       "payload",
                                       NULL
                                      };
    if (!router_object_fields(a, fields) || !bool_field(a, "fail_open")) {
        return false;
    }
    const char *type = router_string(a, "type");
    const cJSON *input = cJSON_GetObjectItemCaseSensitive(a, "input");
    if (!strcmp(type, "drop")) {
        return input == NULL;
    }
    if (!strcmp(type, "emit_event")) {
        return router_object_fields(input, emit) && string_field(input, "source", 31, true) &&
               string_field(input, "event_type", 31, true);
    }
    if (!strcmp(type, "im_send")) {
        if (!router_object_fields(input, message) || !string_field(input, "message", ROUTER_MAX_ARGS_BYTES, true)) {
            return false;
        }
        for (size_t i = 0; message[i]; i++) {
            if (!string_field(input, message[i], ROUTER_MAX_ARGS_BYTES, false)) {
                return false;
            }
        }
        return true;
    }
    if (!strcmp(type, "app_command")) {
        const cJSON *reply = cJSON_GetObjectItemCaseSensitive(input, "reply");
        return router_object_fields(input, command) && string_field(input, "app_id", ROUTER_MAX_ARGS_BYTES, true) &&
               string_field(input, "command", ROUTER_MAX_ARGS_BYTES, true) && (!reply || cJSON_IsBool(reply));
    }
    if (!strcmp(type, "agent_input")) {
        return router_object_fields(input, agent) && string_field(input, "text", ROUTER_MAX_ARGS_BYTES, true) &&
               id_field(input, "session_id") && id_field(input, "request_id");
    }
    if (strcmp(type, "run_script") || !router_object_fields(input, script) ||
            !string_field(input, "path", ROUTER_PATH_BYTES - 1, true)) {
        return false;
    }
    const cJSON *timeout = cJSON_GetObjectItemCaseSensitive(input, "timeout_ms");
    return !timeout || (cJSON_IsNumber(timeout) && timeout->valuedouble >= 1 && timeout->valuedouble <= 30000 &&
                        floor(timeout->valuedouble) == timeout->valuedouble);
}

static bool valid_rule(claw_event_router_handle_t h, const cJSON *r)
{
    static const char *const fields[] = {"id",    "description", "enabled", "consume_on_match", "ack", "vars",
                                         "match", "actions",     NULL
                                        };
    static const char *const match_fields[] = {"event_type",   "event_key", "source",          "channel", "chat_id",
                                               "content_type", "text",      "text_match_rule", NULL
                                              };
    if (!router_object_fields(r, fields) || !string_field(r, "id", ROUTER_ID_BYTES - 1, true) ||
            !string_field(r, "description", 159, false) || !string_field(r, "ack", 255, false) ||
            !bool_field(r, "enabled") || !bool_field(r, "consume_on_match") || !no_legacy_reference(r)) {
        return false;
    }
    const cJSON *vars = cJSON_GetObjectItemCaseSensitive(r, "vars");
    if (vars && !cJSON_IsObject(vars)) {
        return false;
    }
    const cJSON *match = cJSON_GetObjectItemCaseSensitive(r, "match");
    if (match) {
        if (!router_object_fields(match, match_fields)) {
            return false;
        }
        for (size_t i = 0; match_fields[i]; ++i) {
            if (!string_field(match, match_fields[i], ROUTER_FIELD_BYTES - 1, false)) {
                return false;
            }
        }
        const char *mode = router_string(match, "text_match_rule");
        if (mode[0] && strcmp(mode, "prefix") && strcmp(mode, "exact")) {
            return false;
        }
    }
    const cJSON *actions = cJSON_GetObjectItemCaseSensitive(r, "actions");
    if (!cJSON_IsArray(actions) || !cJSON_GetArraySize(actions) ||
            (size_t)cJSON_GetArraySize(actions) > h->config.max_actions_per_rule) {
        return false;
    }
    const cJSON *a;
    cJSON_ArrayForEach(a, actions) if (!valid_action(a)) {
        return false;
    }
    return true;
}

static bool valid_rules(claw_event_router_handle_t h, const cJSON *root)
{
    if (!cJSON_IsArray(root) || !router_json_valid(root) || (size_t)cJSON_GetArraySize(root) > h->config.max_rules) {
        return false;
    }
    const cJSON *r;
    cJSON_ArrayForEach(r, root) {
        if (!valid_rule(h, r)) {
            return false;
        }
        for (const cJSON *p = root->child; p != r; p = p->next) {
            if (!strcmp(router_string(r, "id"), router_string(p, "id"))) {
                return false;
            }
        }
    }
    return true;
}

router_rules_t *router_rules_acquire(claw_event_router_handle_t h)
{
    router_lock(h);
    router_rules_t *r = h->rules;
    if (r) {
        atomic_fetch_add(&r->refs, 1);
    }
    router_unlock(h);
    return r;
}

void router_rules_release(router_rules_t *r)
{
    if (r && atomic_fetch_sub(&r->refs, 1) == 1) {
        claw_event_router_handle_t owner = r->owner;
        size_t bytes = r->bytes;
        router_plans_free(r->plans);
        cJSON_Delete(r->root);
        free(r);
        // Admission may reuse the budget only after its storage is released.
        if (owner) {
            router_lock(owner);
            owner->snapshot_count--;
            owner->snapshot_bytes -= bytes;
            router_unlock(owner);
        }
    }
}

static void install_rules(claw_event_router_handle_t h, router_rules_t *next)
{
    router_lock(h);
    router_rules_t *old = h->rules;
    h->rules = next;
    h->revision = next->revision;
    router_unlock(h);
    router_rules_release(old);
}

static char *suffix(const char *path, const char *ending)
{
    size_t n = strlen(path) + strlen(ending) + 1;
    char *copy = malloc(n);
    if (copy) {
        snprintf(copy, n, "%s%s", path, ending);
    }
    return copy;
}

static esp_err_t read_rules(claw_event_router_handle_t h, const char *path, cJSON **out)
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
    if (length < 0 || (size_t)length > h->config.max_document_bytes) {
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
    if (fread(text, 1, length, file) != (size_t)length) {
        goto done;
    }
    *out = claw_json_parse_bounded(text, length, h->config.max_document_bytes);
    err = valid_rules(h, *out) ? ESP_OK : ESP_ERR_INVALID_ARG;
done:
    if (fclose(file) && err == ESP_OK) {
        err = ESP_FAIL;
    }
    free(text);
    if (err != ESP_OK) {
        cJSON_Delete(*out);
        *out = NULL;
    }
    return err;
}

// FAT may not support replace-by-rename. Preserve the committed file in .bak
// until .new is installed. On failure/crash, never discard that backup.
static esp_err_t write_rules(claw_event_router_handle_t h, const char *json)
{
    if (strlen(json) > h->config.max_document_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    char *temporary = suffix(h->rules_path, ".new"), *backup = suffix(h->rules_path, ".bak");
    char *parent = strdup(h->rules_path);
    esp_err_t err = ESP_ERR_NO_MEM;
    FILE *file = NULL;
    struct stat *info = calloc(1, sizeof(*info));
    if (!temporary || !backup || !parent || !info) {
        goto done;
    }
    err = ESP_FAIL;
    for (char *p = parent + 1; *p; ++p) {
        if (*p == '/') {
            *p = 0;
            // mkdir on a FATFS mount root returns EINVAL, not EEXIST.
            if (stat(parent, info) &&
                    (errno != ENOENT || (mkdir(parent, 0755) && errno != EEXIST) || stat(parent, info))) {
                goto done;
            }
            if (!S_ISDIR(info->st_mode)) {
                goto done;
            }
            *p = '/';
        }
    }
    // Repair an interrupted replacement before beginning another transaction.
    bool exists = stat(h->rules_path, info) == 0;
    if (!exists && errno != ENOENT) {
        goto done;
    }
    if (!exists && stat(backup, info) == 0) {
        if (rename(backup, h->rules_path)) {
            goto done;
        }
        exists = true;
    } else if (!exists && errno != ENOENT) {
        goto done;
    }
    if (exists && !S_ISREG(info->st_mode)) {
        goto done;
    }
    file = fopen(temporary, "wb");
    if (!file) {
        goto done;
    }
    size_t length = strlen(json);
    if (fwrite(json, 1, length, file) != length || fflush(file) || fsync(fileno(file))) {
        goto done;
    }
    if (fclose(file)) {
        file = NULL;
        goto done;
    }
    file = NULL;
    if (exists) {
        if (unlink(backup) && errno != ENOENT) {
            goto done;
        }
        if (rename(h->rules_path, backup)) {
            goto done;
        }
    }
    if (rename(temporary, h->rules_path)) {
        if (exists) {
            (void)rename(backup, h->rules_path);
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
    free(temporary);
    free(backup);
    free(parent);
    free(info);
    return err;
}

// On success this consumes root; on failure its caller still owns root.
static size_t tree_bytes(const cJSON *node)
{
    if (!node) {
        return 0;
    }
    size_t bytes = sizeof(*node);
    if (node->string) {
        bytes += strlen(node->string) + 1;
    }
    if (cJSON_IsString(node)) {
        bytes += strlen(node->valuestring) + 1;
    }
    const cJSON *child;
    cJSON_ArrayForEach(child, node)
    bytes += tree_bytes(child);
    return bytes;
}

static esp_err_t commit_rules(claw_event_router_handle_t h, cJSON *root, bool persist)
{
    router_rules_t *next = calloc(1, sizeof(*next));
    if (!next) {
        return ESP_ERR_NO_MEM;
    }
    next->root = root;
    esp_err_t err = router_compile(next);
    next->bytes = sizeof(*next) + tree_bytes(root) + router_plans_bytes(next->plans);
    router_lock(h);
    if (err == ESP_OK && (h->snapshot_count >= h->config.max_rule_snapshots ||
                          next->bytes > h->config.max_snapshot_bytes - h->snapshot_bytes)) {
        err = ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK && h->revision == UINT64_MAX) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err == ESP_OK) {
        next->owner = h;
        next->revision = h->revision + 1;
        h->snapshot_count++;
        h->snapshot_bytes += next->bytes;
    }
    router_unlock(h);
    if (err == ESP_OK && persist) {
        char *text = cJSON_PrintUnformatted(root);
        err = text ? write_rules(h, text) : ESP_ERR_NO_MEM;
        free(text);
    }
    if (err != ESP_OK) {
        next->root = NULL; // Caller still owns the candidate on failure.
        atomic_init(&next->refs, 1);
        router_rules_release(next);
        return err;
    }
    atomic_init(&next->refs, 1);
    next->root = root;
    install_rules(h, next);
    return ESP_OK;
}

esp_err_t router_rules_load(claw_event_router_handle_t h, bool recover_missing)
{
    xSemaphoreTake(h->edits, portMAX_DELAY);
    router_lock(h);
    bool stopping = h->stopping;
    router_unlock(h);
    if (stopping) {
        xSemaphoreGive(h->edits);
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *root = NULL;
    esp_err_t err = read_rules(h, h->rules_path, &root);
    if (err == ESP_ERR_NOT_FOUND) {
        char *backup = suffix(h->rules_path, ".bak");
        if (!backup) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = read_rules(h, backup, &root);
            if (err == ESP_OK && rename(backup, h->rules_path)) {
                err = ESP_FAIL;
            }
            free(backup);
        }
    }
    bool persist = false;
    if (err == ESP_ERR_NOT_FOUND && recover_missing && h->recovery_path) {
        err = read_rules(h, h->recovery_path, &root);
        persist = err == ESP_OK;
    }
    if (err == ESP_OK) {
        err = commit_rules(h, root, persist);
    }
    if (err != ESP_OK) {
        cJSON_Delete(root);
    }
    xSemaphoreGive(h->edits);
    return err;
}

esp_err_t claw_event_router_reload(claw_event_router_handle_t h)
{
    return h ? router_rules_load(h, false) : ESP_ERR_INVALID_ARG;
}

static cJSON *find_rule(cJSON *root, const char *id)
{
    cJSON *r;
    cJSON_ArrayForEach(r, root) if (!strcmp(router_string(r, "id"), id)) {
        return r;
    }
    return NULL;
}

static esp_err_t read_json(claw_event_router_handle_t h, const char *id, char **out)
{
    if (!h || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    router_rules_t *r = router_rules_acquire(h);
    if (!r) {
        return ESP_ERR_INVALID_STATE;
    }
    const cJSON *value = id ? find_rule(r->root, id) : r->root;
    if (value) {
        *out = cJSON_PrintUnformatted(value);
    }
    router_rules_release(r);
    return *out ? ESP_OK : value ? ESP_ERR_NO_MEM : ESP_ERR_NOT_FOUND;
}

esp_err_t claw_event_router_read_rules(claw_event_router_handle_t h, char **out, uint64_t *revision)
{
    if (!h || !out || !revision) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    router_rules_t *r = router_rules_acquire(h);
    if (!r) {
        return ESP_ERR_INVALID_STATE;
    }
    *out = cJSON_PrintUnformatted(r->root);
    *revision = r->revision;
    router_rules_release(r);
    return *out ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t claw_event_router_replace_rules_json(claw_event_router_handle_t h, const char *json,
                                               uint64_t expected, uint64_t *revision)
{
    if (!h || !json || !expected || !revision) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->edits, portMAX_DELAY);
    router_lock(h);
    bool conflict = h->stopping || expected != h->revision;
    router_unlock(h);
    cJSON *root = NULL;
    esp_err_t err = conflict ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        root = claw_json_parse_bounded(json, strnlen(json, h->config.max_document_bytes + 1), h->config.max_document_bytes);
        err = valid_rules(h, root) ? ESP_OK : ESP_ERR_INVALID_ARG;
    }
    if (err == ESP_OK) {
        err = commit_rules(h, root, true);
    }
    if (err == ESP_OK) {
        *revision = h->revision;
    } else {
        cJSON_Delete(root);
    }
    xSemaphoreGive(h->edits);
    return err;
}

esp_err_t claw_event_router_list_rules_json(claw_event_router_handle_t h, char **out)
{
    return read_json(h, NULL, out);
}

esp_err_t claw_event_router_get_rule_json(claw_event_router_handle_t h, const char *id, char **out)
{
    return id && id[0] ? read_json(h, id, out) : ESP_ERR_INVALID_ARG;
}

typedef enum { EDIT_ADD, EDIT_UPDATE, EDIT_REMOVE } edit_t;
static esp_err_t edit_rules(claw_event_router_handle_t h, edit_t mode, const char *input)
{
    if (!h || !input || !input[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->edits, portMAX_DELAY);
    router_lock(h);
    bool stopping = h->stopping;
    router_unlock(h);
    if (stopping) {
        xSemaphoreGive(h->edits);
        return ESP_ERR_INVALID_STATE;
    }
    cJSON *item = mode == EDIT_REMOVE ? NULL
                  : claw_json_parse_bounded(input, strnlen(input, h->config.max_document_bytes + 1),
                                            h->config.max_document_bytes);
    if (mode != EDIT_REMOVE && (!router_json_valid(item) || !valid_rule(h, item))) {
        cJSON_Delete(item);
        xSemaphoreGive(h->edits);
        return ESP_ERR_INVALID_ARG;
    }
    const char *id = mode == EDIT_REMOVE ? input : router_string(item, "id");
    router_rules_t *r = router_rules_acquire(h);
    cJSON *root = r ? cJSON_Duplicate(r->root, true) : NULL;
    router_rules_release(r);
    esp_err_t err = root ? ESP_OK : ESP_ERR_NO_MEM;
    if (!root) {
        goto done;
    }
    cJSON *old = find_rule(root, id);
    if ((old && mode == EDIT_ADD) || (!old && mode != EDIT_ADD)) {
        err = old ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
        goto done;
    }
    if (mode == EDIT_REMOVE) {
        cJSON_Delete(cJSON_DetachItemViaPointer(root, old));
    } else {
        if (!(old ? cJSON_ReplaceItemViaPointer(root, old, item) : cJSON_AddItemToArray(root, item))) {
            err = ESP_ERR_NO_MEM;
            goto done;
        }
        item = NULL;
    }
    if (!valid_rules(h, root)) {
        err = ESP_ERR_INVALID_SIZE;
        goto done;
    }
    err = commit_rules(h, root, true);
    if (err == ESP_OK) {
        root = NULL;
    }
done:
    cJSON_Delete(root);
    cJSON_Delete(item);
    xSemaphoreGive(h->edits);
    return err;
}

esp_err_t claw_event_router_add_rule_json(claw_event_router_handle_t h, const char *json)
{
    return edit_rules(h, EDIT_ADD, json);
}

esp_err_t claw_event_router_update_rule_json(claw_event_router_handle_t h, const char *json)
{
    return edit_rules(h, EDIT_UPDATE, json);
}

esp_err_t claw_event_router_delete_rule(claw_event_router_handle_t h, const char *id)
{
    return edit_rules(h, EDIT_REMOVE, id);
}

void claw_event_router_free_buffer(void *buffer)
{
    free(buffer);
}
