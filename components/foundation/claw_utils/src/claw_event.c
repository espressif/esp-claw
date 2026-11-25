/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_event.h"
#include "claw_json.h"

#include <stdlib.h>
#include <string.h>

static esp_err_t bounded_text(const char *text, size_t max_bytes)
{
    if (!text) {
        return ESP_OK;
    }
    size_t length = strnlen(text, max_bytes + 1);
    if (length > max_bytes) {
        return ESP_ERR_INVALID_SIZE;
    }
    return claw_json_utf8_valid(text, length) ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static esp_err_t validate(const claw_event_t *event)
{
    // Require a terminator inside every fixed field, before any strlen/strdup.
#define CHECK_FIELD(field)                                                                                             \
    do {                                                                                                               \
        esp_err_t err = bounded_text(event->field, sizeof(event->field) - 1);                                          \
        if (err != ESP_OK)                                                                                             \
            return err;                                                                                                \
    } while (0)
    CHECK_FIELD(event_id);
    CHECK_FIELD(source);
    CHECK_FIELD(event_type);
    CHECK_FIELD(source_channel);
    CHECK_FIELD(target_channel);
    CHECK_FIELD(source_endpoint);
    CHECK_FIELD(target_endpoint);
    CHECK_FIELD(chat_id);
    CHECK_FIELD(sender_id);
    CHECK_FIELD(message_id);
    CHECK_FIELD(correlation_id);
    CHECK_FIELD(content_type);
#undef CHECK_FIELD
    if (event->session_policy < CLAW_SESSION_POLICY_CHAT || event->session_policy > CLAW_SESSION_POLICY_NOSAVE) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = bounded_text(event->text, CLAW_EVENT_MAX_TEXT_BYTES);
    return err != ESP_OK ? err : bounded_text(event->payload_json, CLAW_EVENT_MAX_PAYLOAD_BYTES);
}

esp_err_t claw_event_clone(const claw_event_t *src, claw_event_t *dst)
{
    if (!src || !dst || src == dst) {
        return ESP_ERR_INVALID_ARG;
    }

    memset(dst, 0, sizeof(*dst));
    esp_err_t err = validate(src);
    if (err != ESP_OK) {
        return err;
    }
    memcpy(dst, src, sizeof(*dst));
    dst->text = NULL;
    dst->payload_json = NULL;

    if (src->text) {
        dst->text = strdup(src->text);
        if (!dst->text) {
            memset(dst, 0, sizeof(*dst));
            return ESP_ERR_NO_MEM;
        }
    }
    if (src->payload_json) {
        dst->payload_json = strdup(src->payload_json);
        if (!dst->payload_json) {
            free(dst->text);
            memset(dst, 0, sizeof(*dst));
            return ESP_ERR_NO_MEM;
        }
    }
    return ESP_OK;
}

void claw_event_free(claw_event_t *event)
{
    if (!event) {
        return;
    }
    free(event->text);
    free(event->payload_json);
    memset(event, 0, sizeof(*event));
}

const char *claw_event_session_policy_to_string(claw_session_policy_t policy)
{
    switch (policy) {
    case CLAW_SESSION_POLICY_CHAT:
        return "chat";
    case CLAW_SESSION_POLICY_TRIGGER:
        return "trigger";
    case CLAW_SESSION_POLICY_GLOBAL:
        return "global";
    case CLAW_SESSION_POLICY_EPHEMERAL:
        return "ephemeral";
    case CLAW_SESSION_POLICY_NOSAVE:
        return "nosave";
    default:
        return NULL;
    }
}
