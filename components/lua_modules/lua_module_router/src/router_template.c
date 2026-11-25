/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_internal.h"
#include "claw_json.h"
#include <ctype.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *router_string(const cJSON *object, const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(object, key);
    return cJSON_IsString(v) ? v->valuestring : "";
}

bool router_bool(const cJSON *object, const char *key, bool fallback)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(object, key);
    return v ? cJSON_IsTrue(v) : fallback;
}

bool router_object_fields(const cJSON *object, const char *const *allowed)
{
    if (!cJSON_IsObject(object)) {
        return false;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, object) {
        bool found = false;
        for (size_t i = 0; allowed[i]; ++i) {
            if (!strcmp(item->string, allowed[i])) {
                found = true;
            }
        }
        if (!found) {
            return false;
        }
        for (const cJSON *other = object->child; other != item; other = other->next) {
            if (!strcmp(item->string, other->string)) {
                return false;
            }
        }
    }
    return true;
}

bool router_json_valid(const cJSON *value)
{
    return claw_json_tree_valid(value);
}

const char *router_event_key(const claw_event_t *event)
{
    return !strcmp(event->event_type, "message") ? "text" : event->message_id[0] ? event->message_id : event->event_id;
}

static bool field_matches(const cJSON *match, const char *key, const char *value)
{
    const char *expected = router_string(match, key);
    return !expected[0] || !strcmp(expected, value ? value : "");
}

static const char *skip_space(const char *text)
{
    while (*text && (unsigned char) * text <= 127 && isspace((unsigned char) * text)) {
        ++text;
    }
    return text;
}

bool router_rule_matches(const cJSON *rule, const claw_event_t *event, const char **remainder)
{
    *remainder = "";
    if (!router_bool(rule, "enabled", true)) {
        return false;
    }
    const cJSON *m = cJSON_GetObjectItemCaseSensitive(rule, "match");
    if (!field_matches(m, "event_type", event->event_type) || !field_matches(m, "event_key", router_event_key(event)) ||
            !field_matches(m, "source", event->source) || !field_matches(m, "channel", event->source_channel) ||
            !field_matches(m, "chat_id", event->chat_id) || !field_matches(m, "content_type", event->content_type)) {
        return false;
    }
    const char *expected = router_string(m, "text");
    const char *text = event->text ? event->text : "";
    if (!expected[0]) {
        return true;
    }
    if (strcmp(router_string(m, "text_match_rule"), "prefix")) {
        return !strcmp(expected, text);
    }
    text = skip_space(text);
    size_t length = strlen(expected);
    if (strncmp(text, expected, length)) {
        return false;
    }
    text += length;
    if (*text && ((unsigned char) * text > 127 || !isspace((unsigned char) * text))) {
        return false;
    }
    *remainder = skip_space(text);
    return true;
}

static bool decimal(cJSON *object, const char *key, int64_t value)
{
    char text[24];
    snprintf(text, sizeof(text), "%" PRId64, value);
    return cJSON_AddStringToObject(object, key, text) != NULL;
}

cJSON *router_event_context(const claw_event_t *event)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *e = root ? cJSON_AddObjectToObject(root, "event") : NULL;
    if (!e) {
        goto fail;
    }
#define FIELD(name)                                                                                                    \
    if (!cJSON_AddStringToObject(e, #name, event->name))                                                               \
    goto fail
    FIELD(event_id);
    FIELD(source);
    FIELD(event_type);
    FIELD(source_channel);
    FIELD(target_channel);
    FIELD(source_endpoint);
    FIELD(target_endpoint);
    FIELD(chat_id);
    FIELD(sender_id);
    FIELD(message_id);
    FIELD(correlation_id);
    FIELD(content_type);
#undef FIELD
    if (!cJSON_AddStringToObject(e, "text", event->text ? event->text : "") ||
            !cJSON_AddStringToObject(e, "event_key", router_event_key(event)) ||
            !cJSON_AddStringToObject(e, "session_policy", claw_event_session_policy_to_string(event->session_policy)) ||
            !decimal(e, "session_id", event->session_id) || !decimal(e, "request_id", event->request_id) ||
            !decimal(e, "timestamp_ms", event->timestamp_ms)) {
        goto fail;
    }
    cJSON *payload = event->payload_json ? claw_json_parse_bounded(event->payload_json, strlen(event->payload_json),
                                                                   CLAW_EVENT_MAX_PAYLOAD_BYTES)
                     : cJSON_CreateNull();
    if (!payload || !cJSON_AddItemToObject(e, "payload", payload)) {
        cJSON_Delete(payload);
        goto fail;
    }
    return root;
fail:
    cJSON_Delete(root);
    return NULL;
}

esp_err_t router_rule_context(cJSON *context, const cJSON *rule, const char *remainder)
{
    cJSON_DeleteItemFromObjectCaseSensitive(context, "rule");
    cJSON_DeleteItemFromObjectCaseSensitive(context, "match");
    cJSON_DeleteItemFromObjectCaseSensitive(context, "vars");
    cJSON *r = cJSON_AddObjectToObject(context, "rule");
    cJSON *m = cJSON_AddObjectToObject(context, "match");
    const cJSON *match = cJSON_GetObjectItemCaseSensitive(rule, "match");
    const cJSON *vars = cJSON_GetObjectItemCaseSensitive(rule, "vars");
    cJSON *v = vars ? cJSON_Duplicate(vars, true) : cJSON_CreateObject();
    if (!v || !cJSON_AddItemToObject(context, "vars", v)) {
        cJSON_Delete(v);
        return ESP_ERR_NO_MEM;
    }
    if (!r || !m || !cJSON_AddStringToObject(r, "id", router_string(rule, "id")) ||
            !cJSON_AddStringToObject(m, "text", router_string(match, "text")) ||
            !cJSON_AddStringToObject(m, "rule", router_string(match, "text_match_rule")) ||
            !cJSON_AddStringToObject(m, "remainder", remainder)) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static const cJSON *lookup(const cJSON *context, const char *start, size_t length)
{
    if (!length || length >= 128) {
        return NULL;
    }
    char path[128];
    memcpy(path, start, length);
    path[length] = 0;
    const cJSON *value = context;
    char *part = path;
    while (part && value) {
        char *dot = strchr(part, '.');
        if (dot) {
            *dot++ = 0;
        }
        if (!*part) {
            return NULL;
        }
        value = cJSON_GetObjectItemCaseSensitive(value, part);
        part = dot;
    }
    return value;
}

typedef struct {
    size_t remaining;
    esp_err_t error;
    const cJSON *context;
} render_state_t;
static bool charge(render_state_t *state, size_t n)
{
    if (n > state->remaining) {
        state->error = ESP_ERR_INVALID_SIZE;
        return false;
    }
    state->remaining -= n;
    return true;
}

static cJSON *render_value(const cJSON *value, render_state_t *state, unsigned depth, bool templates);

static cJSON *render_text(const char *text, render_state_t *state, unsigned depth)
{
    const char *start = strstr(text, "{{");
    if (!start) {
        return charge(state, strlen(text)) ? cJSON_CreateString(text) : NULL;
    }
    const char *end = strstr(start + 2, "}}");
    if (!end) {
        state->error = ESP_ERR_INVALID_ARG;
        return NULL;
    }
    const cJSON *value = lookup(state->context, start + 2, end - start - 2);
    if (!value) {
        state->error = ESP_ERR_NOT_FOUND;
        return NULL;
    }
    if (start == text && !end[2]) {
        return render_value(value, state, depth, false);
    }
    char *buffer = calloc(1, state->remaining + 1);
    if (!buffer) {
        return NULL;
    }
    size_t used = 0;
    while (*text) {
        start = strstr(text, "{{");
        size_t length = start ? (size_t)(start - text) : strlen(text);
        if (!charge(state, length)) {
            goto fail;
        }
        memcpy(buffer + used, text, length);
        used += length;
        if (!start) {
            break;
        }
        end = strstr(start + 2, "}}");
        value = end ? lookup(state->context, start + 2, end - start - 2) : NULL;
        if (!value || cJSON_IsArray(value) || cJSON_IsObject(value)) {
            state->error = ESP_ERR_INVALID_ARG;
            goto fail;
        }
        char *scalar = cJSON_IsString(value) ? NULL : cJSON_PrintUnformatted(value);
        const char *replacement = cJSON_IsString(value) ? value->valuestring : scalar;
        if (!replacement) {
            goto fail;
        }
        length = strlen(replacement);
        if (!charge(state, length)) {
            free(scalar);
            goto fail;
        }
        memcpy(buffer + used, replacement, length);
        used += length;
        free(scalar);
        text = end + 2;
    }
    buffer[used] = 0;
    cJSON *result = cJSON_CreateString(buffer);
    free(buffer);
    return result;
fail:
    free(buffer);
    return NULL;
}

static cJSON *render_value(const cJSON *value, render_state_t *state, unsigned depth, bool templates)
{
    if (depth > 16 || !charge(state, 2)) {
        state->error = ESP_ERR_INVALID_SIZE;
        return NULL;
    }
    if (cJSON_IsString(value)) {
        return templates                                   ? render_text(value->valuestring, state, depth)
               : charge(state, strlen(value->valuestring)) ? cJSON_CreateString(value->valuestring)
               : NULL;
    }
    if (!cJSON_IsObject(value) && !cJSON_IsArray(value)) {
        return cJSON_Duplicate(value, false);
    }
    cJSON *out = cJSON_IsObject(value) ? cJSON_CreateObject() : cJSON_CreateArray();
    if (!out) {
        return NULL;
    }
    const cJSON *item;
    cJSON_ArrayForEach(item, value) {
        if (item->string && !charge(state, strlen(item->string) + 3)) {
            goto fail;
        }
        cJSON *copy = render_value(item, state, depth + 1, templates);
        if (!copy ||
                !(cJSON_IsObject(out) ? cJSON_AddItemToObject(out, item->string, copy) : cJSON_AddItemToArray(out, copy))) {
            cJSON_Delete(copy);
            goto fail;
        }
    }
    return out;
fail:
    cJSON_Delete(out);
    return NULL;
}

esp_err_t router_render(const cJSON *value, const cJSON *context, cJSON **out)
{
    *out = NULL;
    render_state_t state = {.remaining = ROUTER_MAX_ARGS_BYTES, .error = ESP_ERR_NO_MEM, .context = context};
    cJSON *result = render_value(value, &state, 0, true);
    if (!result) {
        return state.error;
    }
    char *text = cJSON_PrintUnformatted(result);
    esp_err_t err = !text ? ESP_ERR_NO_MEM : strlen(text) > ROUTER_MAX_ARGS_BYTES ? ESP_ERR_INVALID_SIZE : ESP_OK;
    free(text);
    if (err == ESP_OK) {
        *out = result;
    } else {
        cJSON_Delete(result);
    }
    return err;
}
