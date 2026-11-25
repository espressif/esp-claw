/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_event_json.h"
#include "claw_json.h"
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static bool copy_field(const cJSON *json, const char *key, char *out, size_t size, bool required)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(json, key);
    if (!v) {
        return !required;
    }
    if (!cJSON_IsString(v)) {
        return false;
    }
    size_t n = strlen(v->valuestring);
    if (n >= size || (required && !n) || !claw_json_utf8_valid(v->valuestring, n)) {
        return false;
    }
    memcpy(out, v->valuestring, n + 1);
    return true;
}

static bool decimal_field(const cJSON *json, const char *key, uint64_t maximum, uint64_t *out)
{
    *out = 0;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(json, key);
    if (!v) {
        return true;
    }
    if (!cJSON_IsString(v) || !v->valuestring[0]) {
        return false;
    }
    for (const char *p = v->valuestring; *p; ++p) {
        if (*p < '0' || *p > '9' || *out > (maximum - (*p - '0')) / 10) {
            return false;
        }
        *out = *out * 10 + (*p - '0');
    }
    return true;
}

esp_err_t claw_event_from_json(const cJSON *json, claw_event_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (!cJSON_IsObject(json) || !claw_json_tree_valid(json)) {
        return ESP_ERR_INVALID_ARG;
    }
    static const char *const fields[] = {"event_id",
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
    const cJSON *v;
    cJSON_ArrayForEach(v, json) {
        bool known = false;
        for (size_t i = 0; fields[i]; ++i) {
            if (!strcmp(v->string, fields[i])) {
                known = true;
            }
        }
        if (!known) {
            return ESP_ERR_INVALID_ARG;
        }
        for (const cJSON *p = json->child; p != v; p = p->next) {
            if (!strcmp(p->string, v->string)) {
                return ESP_ERR_INVALID_ARG;
            }
        }
    }
#define COPY(name, required)                                                                                           \
    if (!copy_field(json, #name, out->name, sizeof(out->name), required))                                              \
    return ESP_ERR_INVALID_ARG
    COPY(event_id, false);
    COPY(source, true);
    COPY(event_type, true);
    COPY(source_channel, false);
    COPY(target_channel, false);
    COPY(source_endpoint, false);
    COPY(target_endpoint, false);
    COPY(chat_id, false);
    COPY(sender_id, false);
    COPY(message_id, false);
    COPY(correlation_id, false);
    COPY(content_type, false);
#undef COPY
    uint64_t number;
    if (!decimal_field(json, "session_id", UINT32_MAX, &number)) {
        return ESP_ERR_INVALID_ARG;
    }
    out->session_id = number;
    if (!decimal_field(json, "request_id", UINT32_MAX, &number)) {
        return ESP_ERR_INVALID_ARG;
    }
    out->request_id = number;
    if (!decimal_field(json, "timestamp_ms", INT64_MAX, &number)) {
        return ESP_ERR_INVALID_ARG;
    }
    out->timestamp_ms = number;
    v = cJSON_GetObjectItemCaseSensitive(json, "session_policy");
    if (v) {
        if (!cJSON_IsString(v)) {
            return ESP_ERR_INVALID_ARG;
        }
        bool found = false;
        for (int i = CLAW_SESSION_POLICY_CHAT; i <= CLAW_SESSION_POLICY_NOSAVE; ++i) {
            if (!strcmp(v->valuestring, claw_event_session_policy_to_string(i))) {
                out->session_policy = i;
                found = true;
            }
        }
        if (!found) {
            return ESP_ERR_INVALID_ARG;
        }
    }
    v = cJSON_GetObjectItemCaseSensitive(json, "text");
    if (v && (!cJSON_IsString(v) || strlen(v->valuestring) > CLAW_EVENT_MAX_TEXT_BYTES ||
              !claw_json_utf8_valid(v->valuestring, strlen(v->valuestring)))) {
        return ESP_ERR_INVALID_ARG;
    }
    out->text = v ? strdup(v->valuestring) : NULL;
    if (v && !out->text) {
        return ESP_ERR_NO_MEM;
    }
    v = cJSON_GetObjectItemCaseSensitive(json, "payload");
    out->payload_json = v ? cJSON_PrintUnformatted(v) : NULL;
    esp_err_t err = v && !out->payload_json ? ESP_ERR_NO_MEM
                    : out->payload_json && strlen(out->payload_json) > CLAW_EVENT_MAX_PAYLOAD_BYTES
                    ? ESP_ERR_INVALID_SIZE
                    : ESP_OK;
    if (err != ESP_OK) {
        claw_event_free(out);
    }
    return err;
}
