/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Shared envelope byte fidelity, bounded ownership and allocation failures.
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include "claw_event.h"
#include "unity.h"

static unsigned fail_at, allocation;
char *__real_strdup(const char *text);
char *__wrap_strdup(const char *text)
{
    if (fail_at && ++allocation == fail_at) {
        return NULL;
    }
    return __real_strdup(text);
}

static void empty(const claw_event_t *event)
{
    const unsigned char *bytes = (const unsigned char *)event;
    for (size_t i = 0; i < sizeof(*event); i++) {
        TEST_ASSERT(!bytes[i]);
    }
}

TEST_CASE("event clone keeps bytes, 64 KiB bounds, UTF-8 checks and allocation failures", "[event]")
{
    claw_event_t *source = calloc(1, sizeof(*source));
    claw_event_t *out = calloc(1, sizeof(*out));
    fail_at = 0;
    TEST_ASSERT(source && out);
    source->text = malloc(CLAW_EVENT_MAX_TEXT_BYTES + 2);
    source->payload_json = malloc(CLAW_EVENT_MAX_PAYLOAD_BYTES + 2);
    TEST_ASSERT(source->text && source->payload_json);
    strcpy(source->event_id, "event-1");
    strcpy(source->source, "host");
    strcpy(source->event_type, "message");
    strcpy(source->chat_id, "chat-搜索");
    source->session_id = UINT32_MAX;
    source->request_id = UINT32_MAX - 1;
    source->timestamp_ms = INT64_MAX;
    source->session_policy = CLAW_SESSION_POLICY_TRIGGER;
    memset(source->text, 'x', CLAW_EVENT_MAX_TEXT_BYTES);
    source->text[CLAW_EVENT_MAX_TEXT_BYTES] = 0;
    memset(source->payload_json, ' ', CLAW_EVENT_MAX_PAYLOAD_BYTES);
    source->payload_json[0] = '{';
    source->payload_json[CLAW_EVENT_MAX_PAYLOAD_BYTES - 1] = '}';
    source->payload_json[CLAW_EVENT_MAX_PAYLOAD_BYTES] = 0;
    TEST_ASSERT(claw_event_clone(source, out) == ESP_OK);
    TEST_ASSERT(out->text != source->text && out->payload_json != source->payload_json);
    TEST_ASSERT(!memcmp(out->text, source->text, CLAW_EVENT_MAX_TEXT_BYTES + 1));
    TEST_ASSERT(!memcmp(out->payload_json, source->payload_json, CLAW_EVENT_MAX_PAYLOAD_BYTES + 1));
    TEST_ASSERT(out->session_id == UINT32_MAX && out->request_id == UINT32_MAX - 1 && out->timestamp_ms == INT64_MAX);
    source->text[0] = 'y';
    TEST_ASSERT(out->text[0] == 'x');
    TEST_ASSERT(claw_event_clone(out, out) == ESP_ERR_INVALID_ARG && out->text[0] == 'x');
    claw_event_free(out);
    empty(out);
    claw_event_free(out);

    for (unsigned i = 1; i <= 2; i++) {
        fail_at = i;
        allocation = 0;
        TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_NO_MEM);
        empty(out);
    }
    fail_at = 0;
    source->text[CLAW_EVENT_MAX_TEXT_BYTES] = 'x';
    source->text[CLAW_EVENT_MAX_TEXT_BYTES + 1] = 0;
    TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_SIZE);
    empty(out);
    source->text[CLAW_EVENT_MAX_TEXT_BYTES] = 0;
    source->payload_json[CLAW_EVENT_MAX_PAYLOAD_BYTES] = 'x';
    source->payload_json[CLAW_EVENT_MAX_PAYLOAD_BYTES + 1] = 0;
    TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_SIZE);
    empty(out);
    source->payload_json[CLAW_EVENT_MAX_PAYLOAD_BYTES] = 0;
    source->text[0] = (char)0xff;
    TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_ARG);
    empty(out);
    source->text[0] = 'x';
    source->payload_json[1] = (char)0xc0;
    TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_ARG);
    empty(out);
    source->payload_json[1] = ' ';

#define FIELD(field)                                                                                                   \
    {                                                                                                                  \
        offsetof(claw_event_t, field), sizeof(source->field)                                                           \
    }
    static const struct {
        size_t offset, length;
    } fields[] = {
        FIELD(event_id),       FIELD(source),      FIELD(event_type),      FIELD(source_channel),
        FIELD(target_channel), FIELD(source_endpoint), FIELD(target_endpoint), FIELD(chat_id),
        FIELD(sender_id),      FIELD(message_id),      FIELD(correlation_id),  FIELD(content_type),
    };
#undef FIELD
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        char *field = (char *)source + fields[i].offset;
        memset(field, 'x', fields[i].length);
        TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_SIZE);
        empty(out);
        memset(field, 0, fields[i].length);
        field[0] = (char)0xff;
        TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_ARG);
        empty(out);
        field[0] = 0;
    }
    source->session_policy = (claw_session_policy_t)99;
    TEST_ASSERT(claw_event_clone(source, out) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(!claw_event_session_policy_to_string(source->session_policy));
    for (int policy = CLAW_SESSION_POLICY_CHAT; policy <= CLAW_SESSION_POLICY_NOSAVE; policy++) {
        TEST_ASSERT(claw_event_session_policy_to_string(policy));
    }
    TEST_ASSERT(claw_event_clone(NULL, out) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(claw_event_clone(source, NULL) == ESP_ERR_INVALID_ARG);
    claw_event_free(source);
    free(source);
    free(out);
}
