/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_internal.h"
#include "claw_json.h"
#include "claw_utils_file.h"
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool invalid_rule(router_rule_error_t *detail, const char *scope, const char *field,
                         const char *message)
{
    if (detail) {
        if (strlen(scope) + strlen(field) + 1 >= sizeof(detail->field)) {
            field = "";
        }
        if (scope[0] && field[0]) {
            snprintf(detail->field, sizeof(detail->field), "%s.%s", scope, field);
        } else {
            strlcpy(detail->field, scope[0] ? scope : field, sizeof(detail->field));
        }
        strlcpy(detail->message, message ? message : "", sizeof(detail->message));
    }
    return false;
}

static bool object_fields(const cJSON *object, const char *const *allowed, const char *scope,
                          router_rule_error_t *detail)
{
    if (!cJSON_IsObject(object)) {
        return invalid_rule(detail, scope, "", "Expected an object");
    }
    // The JSON tree has already been checked for duplicate keys.
    const cJSON *item;
    cJSON_ArrayForEach(item, object) {
        size_t i = 0;
        while (allowed[i] && strcmp(item->string, allowed[i])) {
            ++i;
        }
        if (!allowed[i]) {
            const char *message = !scope[0] && !strcmp(item->string, "fail_open")
                                  ? "Set fail_open on an action in actions[]" : "Unknown field";
            return invalid_rule(detail, scope, item->string, message);
        }
    }
    return true;
}

static bool string_field(const cJSON *object, const char *key, size_t max, bool required, const char *scope,
                         router_rule_error_t *detail)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(object, key);
    if (!v && !required) {
        return true;
    }
    if (!cJSON_IsString(v) || (required && !v->valuestring[0])) {
        return invalid_rule(detail, scope, key, required ? "Expected a non-empty string" : "Expected a string");
    }
    if (strlen(v->valuestring) > max) {
        char msg[ROUTER_ERROR_MESSAGE_BYTES];
        snprintf(msg, sizeof(msg), "String exceeds the %zu-byte length limit", max);
        return invalid_rule(detail, scope, key, msg);
    }
    return true;
}

static bool bool_field(const cJSON *object, const char *key, const char *scope, router_rule_error_t *detail)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(object, key);
    return !v || cJSON_IsBool(v) || invalid_rule(detail, scope, key, "Expected a boolean");
}

static bool no_legacy_reference(const cJSON *value)
{
    if (cJSON_IsString(value) && strstr(value->valuestring, "{{last.")) {
        return false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, value) {
        if (!no_legacy_reference(item)) {
            return false;
        }
    }
    return true;
}

static bool id_field(const cJSON *input, const char *key, const char *scope, router_rule_error_t *detail)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(input, key);
    return !value || (cJSON_IsString(value) && value->valuestring[0] && strlen(value->valuestring) <= ROUTER_MAX_ARGS_BYTES) ||
           (cJSON_IsNumber(value) && value->valuedouble >= 1 && value->valuedouble <= UINT32_MAX &&
            floor(value->valuedouble) == value->valuedouble) ||
           invalid_rule(detail, scope, key, "Expected an ID string or a positive 32-bit unsigned integer");
}

static bool valid_action(const cJSON *a, unsigned index, router_rule_error_t *detail)
{
    static const char *const fields[] = {"type", "input", "fail_open", NULL};
    static const char *const script[] = {"path", "args", "timeout_ms", NULL};
    static const char *const message[] = {
        "channel", "chat_id", "message", "message_id", "event_type", "link_url", "link_label", NULL,
    };
    static const char *const agent[] = {"session_id", "request_id", "text", NULL};
    static const char *const command[] = {"app_id", "command", "payload", "reply", NULL};
    static const char *const emit[] = {
        "event_id", "source", "event_type", "source_channel", "target_channel", "source_endpoint", "target_endpoint",
        "chat_id", "sender_id", "message_id", "correlation_id", "content_type", "timestamp_ms", "session_id",
        "request_id", "session_policy", "text", "payload", NULL,
    };
    char action_scope[24];
    char input_scope[32];
    snprintf(action_scope, sizeof(action_scope), "actions[%u]", index);
    snprintf(input_scope, sizeof(input_scope), "actions[%u].input", index);
    if (!object_fields(a, fields, action_scope, detail) || !bool_field(a, "fail_open", action_scope, detail)) {
        return false;
    }
    const char *type = router_string(a, "type");
    const cJSON *input = cJSON_GetObjectItemCaseSensitive(a, "input");
    if (!strcmp(type, "drop")) {
        return !input || invalid_rule(detail, input_scope, "", "The drop action takes no input");
    }
    if (!strcmp(type, "emit_event")) {
        return object_fields(input, emit, input_scope, detail) &&
               string_field(input, "source", 31, true, input_scope, detail) &&
               string_field(input, "event_type", 31, true, input_scope, detail);
    }
    if (!strcmp(type, "im_send")) {
        if (!object_fields(input, message, input_scope, detail)) {
            return false;
        }
        for (size_t i = 0; message[i]; i++) {
            bool required = !strcmp(message[i], "message");
            if (!string_field(input, message[i], ROUTER_MAX_ARGS_BYTES, required, input_scope, detail)) {
                return false;
            }
        }
        return true;
    }
    if (!strcmp(type, "app_command")) {
        return object_fields(input, command, input_scope, detail) &&
               string_field(input, "app_id", ROUTER_MAX_ARGS_BYTES, true, input_scope, detail) &&
               string_field(input, "command", ROUTER_MAX_ARGS_BYTES, true, input_scope, detail) &&
               bool_field(input, "reply", input_scope, detail);
    }
    if (!strcmp(type, "agent_input")) {
        return object_fields(input, agent, input_scope, detail) &&
               string_field(input, "text", ROUTER_MAX_ARGS_BYTES, true, input_scope, detail) &&
               id_field(input, "session_id", input_scope, detail) && id_field(input, "request_id", input_scope, detail);
    }
    if (strcmp(type, "run_script")) {
        return invalid_rule(detail, action_scope, "type",
                            "Expected run_script, emit_event, im_send, agent_input, app_command, or drop");
    }
    if (!object_fields(input, script, input_scope, detail) ||
            !string_field(input, "path", ROUTER_PATH_BYTES - 1, true, input_scope, detail)) {
        return false;
    }
    const cJSON *timeout = cJSON_GetObjectItemCaseSensitive(input, "timeout_ms");
    return !timeout || (cJSON_IsNumber(timeout) && timeout->valuedouble >= 1 && timeout->valuedouble <= 30000 &&
                        floor(timeout->valuedouble) == timeout->valuedouble) ||
           invalid_rule(detail, input_scope, "timeout_ms", "Expected an integer from 1 to 30000 milliseconds");
}

static bool valid_rule(claw_event_router_handle_t h, const cJSON *r, router_rule_error_t *detail)
{
    static const char *const fields[] = {
        "id", "description", "enabled", "consume_on_match", "ack", "vars", "match", "actions", NULL,
    };
    static const char *const match_fields[] = {
        "event_type", "event_key", "source", "channel", "chat_id", "content_type", "text", "text_match_rule", NULL,
    };
    if (!object_fields(r, fields, "", detail) || !string_field(r, "id", ROUTER_ID_BYTES - 1, true, "", detail) ||
            !string_field(r, "description", ROUTER_DESCRIPTION_MAX_BYTES, false, "", detail) ||
            !string_field(r, "ack", 255, false, "", detail) ||
            !bool_field(r, "enabled", "", detail) || !bool_field(r, "consume_on_match", "", detail)) {
        return false;
    }
    if (!no_legacy_reference(r)) {
        return invalid_rule(detail, "", "", "The last.* template is unavailable");
    }
    const cJSON *vars = cJSON_GetObjectItemCaseSensitive(r, "vars");
    if (vars && !cJSON_IsObject(vars)) {
        return invalid_rule(detail, "", "vars", "Expected an object");
    }
    const cJSON *match = cJSON_GetObjectItemCaseSensitive(r, "match");
    if (match) {
        if (!object_fields(match, match_fields, "match", detail)) {
            return false;
        }
        for (size_t i = 0; match_fields[i]; ++i) {
            if (!string_field(match, match_fields[i], ROUTER_FIELD_BYTES - 1, false, "match", detail)) {
                return false;
            }
        }
        const char *mode = router_string(match, "text_match_rule");
        if (mode[0] && strcmp(mode, "prefix") && strcmp(mode, "exact")) {
            return invalid_rule(detail, "match", "text_match_rule", "Expected exact or prefix");
        }
    }
    const cJSON *actions = cJSON_GetObjectItemCaseSensitive(r, "actions");
    if (!cJSON_IsArray(actions) || !actions->child) {
        return invalid_rule(detail, "", "actions", "Expected a non-empty array of actions");
    }
    if ((size_t)cJSON_GetArraySize(actions) > h->config.max_actions_per_rule) {
        return invalid_rule(detail, "", "actions", "Too many actions in the rule");
    }
    unsigned index = 1;
    const cJSON *a;
    cJSON_ArrayForEach(a, actions) {
        if (!valid_action(a, index++, detail)) {
            return false;
        }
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
        if (!valid_rule(h, r, NULL)) {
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

static esp_err_t write_rules(claw_event_router_handle_t h, const char *json)
{
    size_t length = strlen(json);
    if (length > h->config.max_document_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    esp_err_t err = claw_utils_file_make_parent_dirs(h->rules_path);
    return err == ESP_OK ? claw_utils_file_write_atomic(h->rules_path, json, length) : err;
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

esp_err_t router_rules_load(claw_event_router_handle_t h, bool recover)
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
    // A crash between the two FAT renames leaves the previous committed rules in `.bak`.
    esp_err_t err = claw_utils_file_restore_backup(h->rules_path);
    if (err == ESP_OK) {
        err = read_rules(h, h->rules_path, &root);
    }
    if (recover && h->recovery_path && (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_INVALID_SIZE)) {
        // Startup must not fail on unusable user rules; keep them aside and fall back to the defaults.
        err = claw_utils_file_quarantine(h->rules_path);
        if (err == ESP_OK) {
            err = ESP_ERR_NOT_FOUND;
        }
    }
    bool persist = false;
    if (err == ESP_ERR_NOT_FOUND && recover && h->recovery_path) {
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

esp_err_t router_edit_rule_json(claw_event_router_handle_t h, router_rule_edit_t edit, const char *input,
                                const char *before_rule_id, router_rule_error_t *detail)
{
    if (detail) {
        *detail = (router_rule_error_t) {
            0
        };
    }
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
    cJSON *item = edit == ROUTER_RULE_REMOVE ? NULL
                  : claw_json_parse_bounded(input, strnlen(input, h->config.max_document_bytes + 1),
                                            h->config.max_document_bytes);
    cJSON *root = NULL;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (edit != ROUTER_RULE_REMOVE) {
        if (!router_json_valid(item)) {
            invalid_rule(detail, "", "", "Expected valid JSON with unique keys within the document limits");
            goto done;
        }
        if (!valid_rule(h, item, detail)) {
            goto done;
        }
    }
    const char *id = edit == ROUTER_RULE_REMOVE ? input : router_string(item, "id");
    router_rules_t *r = router_rules_acquire(h);
    root = r ? cJSON_Duplicate(r->root, true) : NULL;
    router_rules_release(r);
    if (!root) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    cJSON *old = find_rule(root, id);
    if ((old && edit == ROUTER_RULE_ADD) || (!old && edit != ROUTER_RULE_ADD)) {
        invalid_rule(detail, "", "id", old ? "Rule ID already exists" : "Rule ID does not exist");
        err = old ? ESP_ERR_INVALID_STATE : ESP_ERR_NOT_FOUND;
        goto done;
    }
    if (edit == ROUTER_RULE_REMOVE) {
        cJSON_Delete(cJSON_DetachItemViaPointer(root, old));
    } else {
        bool added;
        if (before_rule_id) {
            int position = 0;
            const cJSON *anchor = root->child;
            while (anchor && strcmp(router_string(anchor, "id"), before_rule_id)) {
                ++position;
                anchor = anchor->next;
            }
            if (!anchor) {
                invalid_rule(detail, "", "before_rule_id", "Anchor rule does not exist");
                err = ESP_ERR_NOT_FOUND;
                goto done;
            }
            added = cJSON_InsertItemInArray(root, position, item);
        } else {
            added = old ? cJSON_ReplaceItemViaPointer(root, old, item) : cJSON_AddItemToArray(root, item);
        }
        if (!added) {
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
    return router_edit_rule_json(h, ROUTER_RULE_ADD, json, NULL, NULL);
}

esp_err_t claw_event_router_update_rule_json(claw_event_router_handle_t h, const char *json)
{
    return router_edit_rule_json(h, ROUTER_RULE_UPDATE, json, NULL, NULL);
}

esp_err_t claw_event_router_delete_rule(claw_event_router_handle_t h, const char *id)
{
    return router_edit_rule_json(h, ROUTER_RULE_REMOVE, id, NULL, NULL);
}

void claw_event_router_free_buffer(void *buffer)
{
    free(buffer);
}
