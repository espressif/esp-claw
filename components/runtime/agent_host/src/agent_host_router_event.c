/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Agent stream event -> claw_event_t translation; no routing or IM side effects.
#include "agent_host_router_event.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "cJSON.h"
#include "esp_timer.h"

#define PERMISSION_MESSAGE_MAX (128 * 1024)

static bool add_string(cJSON *json, const char *key, const char *text)
{
    return cJSON_AddStringToObject(json, key, text ? text : "") != NULL;
}

static bool add_counter(cJSON *json, const char *key, uint64_t value)
{
    char text[24];
    snprintf(text, sizeof(text), "%" PRIu64, value);
    return add_string(json, key, text);
}

static char *operation_message(const agent_host_event_t *view, const claw_agent_tool_call_event_t *call)
{
    if (!view->approval_code || !view->route || !call->name || !call->arguments_json) {
        return NULL;
    }
    cJSON *args = cJSON_Parse(call->arguments_json);
    char *detail = NULL, *text = NULL;
    const char *channel = view->route->channel;
    bool buttons = !strcmp(channel, "telegram") || !strcmp(channel, "feishu");
    const char *reason = cJSON_GetStringValue(cJSON_GetObjectItem(args, "reason"));
    const char *app = cJSON_GetStringValue(cJSON_GetObjectItem(args, "app_id"));
    const char *root = cJSON_GetStringValue(cJSON_GetObjectItem(args, "data_root"));
    const cJSON *delay = cJSON_GetObjectItem(args, "delay_ms");
    if (!strcmp(call->name, "system.restart") && cJSON_IsNumber(delay) && reason) {
        if (asprintf(&detail, "设备将在 %d 毫秒后重启，连接会暂时中断。\n原因：%s", delay->valueint, reason) < 0) {
            detail = NULL;
        }
    } else if (!strcmp(call->name, "app.remove") && app) {
        if (asprintf(&detail, "删除应用「%s」？", app) < 0) {
            detail = NULL;
        }
    } else if (!strcmp(call->name, "storage.format_data") && root) {
        if (asprintf(&detail, "清空 DATA（%s）的全部文件并重启设备？此操作不可撤销。", root) < 0) {
            detail = NULL;
        }
    }
    cJSON_Delete(args);
    if (detail) {
        char reply[96];
        if (buttons) {
            strlcpy(reply, "请发起人点击下方按钮。", sizeof(reply));
        } else {
            snprintf(reply, sizeof(reply), "请发起人回复「确认 %u」或「取消」。", (unsigned)view->approval_code);
        }
        if (asprintf(&text, "操作确认（60 秒内有效）\n%s\n%s", detail, reply) < 0) {
            text = NULL;
        }
        free(detail);
        detail = NULL;
    }
    return text;
}

static char *permission_message(const claw_agent_input_requested_event_t *request)
{
    const char *name = request->tool_call.name ? request->tool_call.name : "unknown";
    const char *args = request->tool_call.arguments_json ? request->tool_call.arguments_json : "{}";
    const char *reason = request->reason ? request->reason : "";
    if (strlen(name) > PERMISSION_MESSAGE_MAX || strlen(args) > PERMISSION_MESSAGE_MAX ||
            strlen(reason) > PERMISSION_MESSAGE_MAX) {
        return NULL;
    }
    const char *format = "Permission approval needed:\nTool: %s\nArguments: %s\nReason: %s\n\nReply with approval or rejection.";
    int size = snprintf(NULL, 0, format, name, args, reason);
    if (size < 0 || size > PERMISSION_MESSAGE_MAX) {
        return NULL;
    }
    char *message = malloc((size_t)size + 1);
    if (message) {
        snprintf(message, (size_t)size + 1, format, name, args, reason);
    }
    return message;
}

static const char *routed_kind_name(claw_agent_event_kind_t kind)
{
    switch (kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED:      return "turn_started";
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED:   return "input_requested";
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:        return "output";
    case CLAW_AGENT_EVENT_KIND_TOOL_RESULT:       return "tool_call";
    case CLAW_AGENT_EVENT_KIND_ITERATION_STARTED: return "iteration_started";
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED:        return "turn_ended";
    case CLAW_AGENT_EVENT_KIND_ERROR:             return "error";
    case CLAW_AGENT_EVENT_KIND_CLOSED:            return "closed";
    case CLAW_AGENT_EVENT_KIND_USAGE:             return "usage";
    default:                                      return NULL;
    }
}

static esp_err_t translate(const agent_host_event_t *view, const char *kind, agent_host_router_event_t *routed, cJSON *payload)
{
    const claw_agent_event_t *raw = view->event;
    claw_event_t *event = &routed->event;
    const char *type = "agent_event", *content = NULL;
    bool ok = true;
    switch (raw->kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED:
        ok = add_counter(payload, "turn_id", raw->data.turn_started.turn_id) &&
             add_counter(payload, "source_turn_id", raw->data.turn_started.source_turn_id) &&
             add_string(payload, "origin",
                        raw->data.turn_started.origin == CLAW_AGENT_TURN_ORIGIN_USER ? "user" : "tool_call");
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED: {
        const claw_agent_input_requested_event_t *r = &raw->data.input_requested;
        bool operation = r->kind == CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL;
        if (!r->request_id || (!operation && r->kind != CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL)) {
            return ESP_ERR_INVALID_ARG;
        }
        type = "out_message";
        content = "input_request";
        routed->text = operation ? operation_message(view, &r->tool_call) : permission_message(r);
        event->text = routed->text;
        event->request_id = r->request_id;
        ok = routed->text && add_counter(payload, "request_id", r->request_id) &&
             add_string(payload, "input_kind", operation ? "operation_approval" : "permission_approval") &&
             add_string(payload, "tool_call_id", r->tool_call.id) && add_string(payload, "tool_name", r->tool_call.name) &&
             add_string(payload, "arguments_json", r->tool_call.arguments_json) && add_string(payload, "reason", r->reason);
        break;
    }
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
        type = "out_message";
        content = "text";
        event->text = (char *)view->text;
        ok = add_counter(payload, "turn_id", view->turn_id);
        break;
    case CLAW_AGENT_EVENT_KIND_TOOL_RESULT: {
        const claw_agent_tool_result_event_t *result = &raw->data.tool_result;
        type = "agent_stage";
        event->text = result->background ? "Tool running in background" : result->ok ? "Tool completed" : "Tool failed";
        ok = add_string(payload, "tool_call_id", result->call.id) &&
             add_string(payload, "tool_name", result->call.name) &&
             add_string(payload, "arguments_json", result->call.arguments_json) &&
             cJSON_AddBoolToObject(payload, "ok", result->ok) &&
             cJSON_AddBoolToObject(payload, "background", result->background);
        break;
    }
    case CLAW_AGENT_EVENT_KIND_ITERATION_STARTED:
        ok = add_counter(payload, "iteration_id", raw->data.iteration.iteration_id);
        break;
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
        ok = add_counter(payload, "turn_id", raw->data.turn_ended.turn_id);
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        type = "out_message";
        event->text = raw->data.error.message ? raw->data.error.message : "Agent request failed";
        ok = add_string(payload, "message", event->text);
        break;
    case CLAW_AGENT_EVENT_KIND_CLOSED:
        break;
    case CLAW_AGENT_EVENT_KIND_USAGE: {
        const claw_agent_usage_event_t *u = &raw->data.usage;
#define USAGE(field)                                                                                                   \
(u->field == UINT64_MAX ? cJSON_AddNullToObject(payload, #field) != NULL : add_counter(payload, #field, u->field))
        ok = USAGE(input_tokens) && USAGE(output_tokens) && USAGE(cache_read_tokens) && USAGE(cache_write_tokens);
#undef USAGE
        break;
    }
    default:
        // Streaming fragments and unknown kinds bypass routing.
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!ok || !add_string(payload, "kind", kind)) {
        return ESP_ERR_NO_MEM;
    }
    strcpy(event->event_type, type);
    strcpy(event->content_type, content ? content : kind);
    return ESP_OK;
}

static esp_err_t fill_header(const agent_host_event_t *view, claw_event_t *event)
{
    strcpy(event->source, "agent");
    event->session_id = view->session_id;
    event->session_policy = CLAW_SESSION_POLICY_CHAT;
    struct timeval now;
    gettimeofday(&now, NULL);
    event->timestamp_ms = (int64_t)now.tv_sec * 1000 + now.tv_usec / 1000;
    snprintf(event->event_id, sizeof(event->event_id), "agent-%" PRIu32 "-%" PRId64, view->session_id,
             esp_timer_get_time());
    if (!view->route) {
        return ESP_OK;
    }
    // Service rejects oversized routes. Router channel has a smaller bound.
    if (strlen(view->route->channel) >= sizeof(event->target_channel)) {
        return ESP_ERR_INVALID_SIZE;
    }
    strlcpy(event->source_channel, view->route->channel, sizeof(event->source_channel));
    strlcpy(event->target_channel, view->route->channel, sizeof(event->target_channel));
    strlcpy(event->chat_id, view->route->chat_id, sizeof(event->chat_id));
    strlcpy(event->target_endpoint, view->route->chat_id, sizeof(event->target_endpoint));
    strlcpy(event->correlation_id, view->route->correlation_id, sizeof(event->correlation_id));
    return ESP_OK;
}

esp_err_t agent_host_router_event_create(const agent_host_event_t *view, agent_host_router_event_t **out)
{
    if (!view || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    // Skip heap allocations for streaming fragments and other unrouted events.
    const char *kind = (view->kind == AGENT_HOST_STREAM && view->event)
                       ? routed_kind_name(view->event->kind) : NULL;
    if (!kind) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    agent_host_router_event_t *routed = calloc(1, sizeof(*routed));
    cJSON *payload = cJSON_CreateObject();
    esp_err_t err = routed && payload ? translate(view, kind, routed, payload) : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = fill_header(view, &routed->event);
    }
    if (err == ESP_OK) {
        routed->payload_json = cJSON_PrintUnformatted(payload);
        routed->event.payload_json = routed->payload_json;
        err = routed->payload_json ? ESP_OK : ESP_ERR_NO_MEM;
    }
    cJSON_Delete(payload);
    if (err != ESP_OK) {
        agent_host_router_event_free(routed);
        return err;
    }
    *out = routed;
    return ESP_OK;
}

void agent_host_router_event_free(agent_host_router_event_t *routed)
{
    if (!routed) {
        return;
    }
    free(routed->text);
    free(routed->payload_json);
    free(routed);
}
