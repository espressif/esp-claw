/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native scalar fast path. JSON compatibility rendering remains lazy and intact.
#include "router_internal.h"
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *literal;
    size_t length;
    size_t offset;
    bool field, text;
} segment_t;
struct router_plan_t {
    const cJSON *node;
    segment_t *segments;
    size_t count;
    size_t capacity;
    struct router_plan_t *next;
};
typedef struct {
    const char *name;
    size_t offset;
} field_t;
#define FIELD(name) {"event." #name, offsetof(claw_event_t, name)}
static const field_t fields[] = {
    FIELD(event_id), FIELD(source), FIELD(event_type), FIELD(source_channel), FIELD(target_channel),
    FIELD(source_endpoint), FIELD(target_endpoint), FIELD(chat_id), FIELD(sender_id), FIELD(message_id),
    FIELD(correlation_id), FIELD(content_type), FIELD(text),
};
#undef FIELD

static bool field_segment(segment_t *segment, const char *name, size_t length)
{
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        if (strlen(fields[i].name) == length && !strncmp(name, fields[i].name, length)) {
            segment->field = true;
            segment->offset = fields[i].offset;
            segment->text = !strcmp(fields[i].name, "event.text");
            return true;
        }
    }
    return false;
}

static esp_err_t compile_scalar(router_rules_t *rules, const cJSON *node)
{
    if (!cJSON_IsString(node)) {
        return ESP_OK;
    }
    const char *text = node->valuestring;
    if (!strstr(text, "{{")) {
        return ESP_OK;    // Literal borrows the immutable rule without a descriptor.
    }
    size_t capacity = 1;
    for (const char *p = text; (p = strstr(p, "{{")); p += 2) {
        capacity += 2;
    }
    if (capacity > 65) {
        return ESP_OK;    // Bound compiler memory; larger expressions use compatibility renderer.
    }
    router_plan_t *plan = calloc(1, sizeof(*plan));
    if (!plan) {
        return ESP_ERR_NO_MEM;
    }
    plan->segments = calloc(capacity, sizeof(*plan->segments));
    if (!plan->segments) {
        free(plan);
        return ESP_ERR_NO_MEM;
    }
    plan->node = node;
    plan->capacity = capacity;
    while (*text) {
        const char *start = strstr(text, "{{");
        size_t length = start ? (size_t)(start - text) : strlen(text);
        if (length) {
            plan->segments[plan->count++] = (segment_t) {
                .literal = text, .length = length
            };
        }
        if (!start) {
            break;
        }
        const char *end = strstr(start + 2, "}}");
        if (!end || !field_segment(&plan->segments[plan->count], start + 2, end - start - 2)) {
            router_plans_free(plan);
            return ESP_OK; // Arbitrary vars, payload and typed JSON retain old semantics.
        }
        plan->count++;
        text = end + 2;
    }
    plan->next = rules->plans;
    rules->plans = plan;
    return ESP_OK;
}

esp_err_t router_compile(router_rules_t *rules)
{
    const cJSON *rule, *action, *field;
    cJSON_ArrayForEach(rule, rules->root) {
        esp_err_t err = compile_scalar(rules, cJSON_GetObjectItemCaseSensitive(rule, "ack"));
        if (err != ESP_OK) {
            return err;
        }
        cJSON_ArrayForEach(action, cJSON_GetObjectItemCaseSensitive(rule, "actions")) {
            const char *type = router_string(action, "type");
            if (strcmp(type, "im_send") && strcmp(type, "agent_input")) {
                continue;
            }
            cJSON_ArrayForEach(field, cJSON_GetObjectItemCaseSensitive(action, "input")) {
                err = compile_scalar(rules, field);
                if (err != ESP_OK) {
                    return err;
                }
            }
        }
    }
    return ESP_OK;
}

void router_plans_free(router_plan_t *plan)
{
    while (plan) {
        router_plan_t *next = plan->next;
        free(plan->segments);
        free(plan);
        plan = next;
    }
}

size_t router_plans_bytes(const router_plan_t *plan)
{
    size_t bytes = 0;
    for (; plan; plan = plan->next) {
        bytes += sizeof(*plan) + plan->capacity * sizeof(segment_t);
    }
    return bytes;
}

static const char *segment_value(const segment_t *segment, const claw_event_t *event)
{
    if (!segment->field) {
        return segment->literal;
    }
    if (segment->text) {
        return event->text ? event->text : "";
    }
    return (const char *)event + segment->offset;
}

esp_err_t router_scalar(router_rules_t *rules, const cJSON *node, const claw_event_t *event,
                        const char **value, char **owned)
{
    *value = "";
    *owned = NULL;
    if (!node) {
        return ESP_OK;
    }
    if (!cJSON_IsString(node)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!strstr(node->valuestring, "{{")) {
        *value = node->valuestring;
        return ESP_OK;
    }
    router_plan_t *plan = rules->plans;
    while (plan && plan->node != node) {
        plan = plan->next;
    }
    if (!plan) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (plan->count == 1 && plan->segments[0].field) {
        *value = segment_value(&plan->segments[0], event);
        return strlen(*value) <= ROUTER_MAX_ARGS_BYTES ? ESP_OK : ESP_ERR_INVALID_SIZE;
    }
    size_t length = 0;
    for (size_t i = 0; i < plan->count; i++) {
        segment_t *s = &plan->segments[i];
        size_t n = s->field ? strlen(segment_value(s, event)) : s->length;
        if (n > ROUTER_MAX_ARGS_BYTES - length) {
            return ESP_ERR_INVALID_SIZE;
        }
        length += n;
    }
    char *buffer = malloc(length + 1);
    if (!buffer) {
        return ESP_ERR_NO_MEM;
    }
    size_t used = 0;
    for (size_t i = 0; i < plan->count; i++) {
        segment_t *s = &plan->segments[i];
        const char *part = segment_value(s, event);
        size_t n = s->field ? strlen(part) : s->length;
        memcpy(buffer + used, part, n);
        used += n;
    }
    buffer[used] = 0;
    *value = *owned = buffer;
    return ESP_OK;
}
