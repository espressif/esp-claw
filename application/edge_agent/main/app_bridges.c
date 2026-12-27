/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "app_bridges.h"
#include <inttypes.h>
#include <string.h>
#include "agent_host_router_event.h"
#include "cJSON.h"
#include "claw_im_session.h"
#include "claw_im_gateway.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "wifi_manager.h"

static const char *TAG = "app_bridges";

esp_err_t app_bridges_app_command(void *ctx, const claw_execution_context_t *host, const char *rule,
                                  const char *app_id, const char *command, const char *payload_json, claw_router_command_id_t reply_id)
{
    app_bridges_t *bridges = ctx;
    const claw_app_command_source_t source = {.host = host, .rule = rule};
    return claw_app_service_send_command(bridges->apps, &source, app_id, command, payload_json, reply_id);
}

#if CONFIG_APP_AGENT_EVENT_LOG
static void trace_agent_event(const agent_host_event_t *view)
{
    const claw_agent_event_t *raw = view->event;
    bool tool = raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED || raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT;
    if (!tool && raw->kind != CLAW_AGENT_EVENT_KIND_TURN_STARTED && raw->kind != CLAW_AGENT_EVENT_KIND_TURN_ENDED &&
            raw->kind != CLAW_AGENT_EVENT_KIND_ERROR) {
        return;
    }
    const char *raw_name = raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED ? raw->data.tool_call.name :
                           raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_RESULT ? raw->data.tool_result.call.name : NULL;
    const char *name = raw_name ? raw_name : "";
    const char *stage = !tool ? "turn" : raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED ? "tool_start" : "tool_result";
    ESP_LOGI("agent_trace", "session=%" PRIu32 " turn=%" PRIu32 " kind=%d stage=%s tool=%.64s", view->session_id,
             view->turn_id, (int)raw->kind, stage, name);
}
#endif

static void approval_delivered(esp_err_t result, void *ctx)
{
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Approval delivery failed: %s", esp_err_to_name(result));
    }
}

esp_err_t app_bridges_agent_event(const agent_host_event_t *view, void *ctx)
{
    app_bridges_t *bridges = ctx;
#if CONFIG_APP_AGENT_EVENT_LOG
    if (view->kind == AGENT_HOST_STREAM) {
        trace_agent_event(view);
    }
#endif
    bool operation = view->kind == AGENT_HOST_STREAM && view->event->kind == CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED &&
                     view->event->data.input_requested.kind == CLAW_AGENT_INPUT_REQUEST_KIND_OPERATION_APPROVAL;
    // Web IM renders the live request in its own thread, never as a second persistent notice.
    if (operation && view->route && !strcmp(view->route->channel, "web")) {
        return ESP_OK;
    }
    agent_host_router_event_t *routed = NULL;
    esp_err_t err = agent_host_router_event_create(view, &routed);
    if (err == ESP_ERR_NOT_SUPPORTED) {
        return ESP_OK;
    }
    claw_im_session_handle_t sessions = claw_im_host_get_session(bridges->im);
    bool tracked = false;
    if (err == ESP_OK && view->event->kind == CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED &&
            routed->event.target_channel[0] && routed->event.target_endpoint[0]) {
        err = claw_im_session_note_input_request(sessions, routed->event.target_channel, routed->event.target_endpoint,
                                                 view->session_id, routed->event.request_id);
        tracked = err == ESP_OK;
    }
    if (err == ESP_OK && operation) {
        // Send the exact trusted prompt to the original chat without editable rule transformations.
        const claw_im_gateway_message_t message = {
            .channel = routed->event.target_channel, .chat_id = routed->event.target_endpoint,
            .message = routed->event.text, .message_id = routed->event.correlation_id,
            .session_id = view->session_id, .approval_request = routed->event.request_id
        };
        err = claw_im_gateway_try_send_message_async(claw_im_host_get_gateway(bridges->im), &message, approval_delivered, NULL);
    } else if (err == ESP_OK) {
        err = claw_event_router_publish_native(bridges->router, &routed->event, APP_ROUTER_AGENT_PRINCIPAL);
    }
    if (err != ESP_OK && tracked) {
        (void)claw_im_session_clear_input_request(sessions, view->session_id, routed->event.request_id);
    }
    agent_host_router_event_free(routed);
    if (view->event->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END && (err == CLAW_LUA_ERR_BUSY || err == ESP_ERR_NO_MEM)) {
        return ESP_ERR_NOT_FINISHED;
    }
    return err;
}

esp_err_t app_bridges_agent_input(void *ctx, const claw_event_router_input_t *input,
                                  const claw_event_router_action_context_t *action)
{
    app_bridges_t *bridges = ctx;
    uint64_t id = input->session_id ? input->session_id : action->execution->session_id;
    if (!id || id > UINT32_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    const agent_host_input_control_t control = {
        .sender_id = action->native_event ? action->native_event->sender_id : NULL,
        .stop_requested = action->stop_requested, .stop_ctx = action->stop_ctx,
        .deadline_us = action->execution->deadline_us,
        .complete = action->complete, .complete_ctx = action->complete_ctx
    };
    return agent_host_session_input_async(bridges->agent, action->execution, (uint32_t)id,
                                          input->request_id ? input->request_id : action->execution->request_id,
                                          input->text, &control);
}

// Only the original reply is owned by the transcript. The same producer also
// publishes errors and approval prompts, and rules can rewrite a delivery.
static bool is_agent_reply(const claw_event_router_action_context_t *action, const claw_im_gateway_message_t *message)
{
    const claw_execution_context_t *execution = action->execution;
    const claw_event_t *event = action->native_event;
    return event && execution->source == CLAW_EXECUTION_ROUTER && !execution->event_hops && execution->principal &&
           !strcmp(execution->principal, APP_ROUTER_AGENT_PRINCIPAL) && event->session_id &&
           event->session_id == message->session_id && !strcmp(event->event_type, "out_message") &&
           !strcmp(event->content_type, "text") && !strcmp(event->target_channel, message->channel) &&
           !strcmp(event->target_endpoint, message->chat_id) && event->text && message->message &&
           !strcmp(event->text, message->message);
}

esp_err_t app_bridges_send_message(void *ctx, const claw_event_router_message_t *input,
                                   const claw_event_router_action_context_t *action)
{
    app_bridges_t *bridges = ctx;
    const claw_execution_context_t *execution = action->execution;
    const char *channel = input->channel && input->channel[0] ? input->channel : execution->channel;
    const char *chat = input->chat_id && input->chat_id[0] ? input->chat_id : execution->chat_id;
    if (!channel || !channel[0] || !chat || !chat[0]) {
        return ESP_ERR_INVALID_ARG;
    }
    // Model and MCP callers may only answer their own conversation.
    if ((execution->source == CLAW_EXECUTION_MODEL || execution->source == CLAW_EXECUTION_MCP) &&
            (!execution->channel || !execution->chat_id || strcmp(channel, execution->channel) ||
             strcmp(chat, execution->chat_id))) {
        return ESP_ERR_NOT_ALLOWED;
    }
    const claw_im_gateway_control_t control = {
        .stop_requested = action->stop_requested, .ctx = action->stop_ctx, .deadline_us = execution->deadline_us
    };
    claw_im_gateway_message_t message = {
        .channel = channel, .chat_id = chat, .message = input->message, .message_id = input->message_id,
        .session_id = execution->session_id,
        .event_type = input->event_type, .link_url = input->link_url, .link_label = input->link_label,
        .control = &control
    };
    message.agent_output = is_agent_reply(action, &message);
    return claw_im_gateway_try_send_message_async(claw_im_host_get_gateway(bridges->im), &message, action->complete,
                                                  action->complete_ctx);
}

// Result side effects require the original trusted native producer.
void app_bridges_on_result(const claw_event_t *event, const claw_event_router_result_t *result,
                           const claw_execution_context_t *execution, void *ctx)
{
    app_bridges_t *bridges = ctx;
    if (!event || !result || !execution || execution->source != CLAW_EXECUTION_ROUTER || !execution->principal ||
            execution->event_hops || execution->session_id != event->session_id ||
            execution->request_id != event->request_id) {
        return;
    }
    bool processed = result->last_error == ESP_OK && result->action_count && result->route != CLAW_EVENT_ROUTER_DROPPED;
    if (!strcmp(execution->principal, APP_ROUTER_SCHEDULER_PRINCIPAL) && !strcmp(event->source, "scheduler")) {
        if (!bridges->scheduler) {
            return;
        }
        esp_err_t outcome = result->last_error == ESP_OK && !processed ? ESP_ERR_NOT_FOUND : result->last_error;
        esp_err_t err = claw_scheduler_service_complete_event(bridges->scheduler, event->event_id, outcome);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "Cannot save scheduler completion: %s", esp_err_to_name(err));
        }
        return;
    }
    if (!strcmp(execution->principal, APP_ROUTER_AGENT_PRINCIPAL) && !strcmp(event->source, "agent") &&
            !strcmp(event->event_type, "out_message") && event->session_id)
        // A successful arbitrary Lua action proves processing, not an IM send.
    {
        (void)claw_im_host_record_delivery(bridges->im, event->session_id, event->request_id, processed);
    }
}

esp_err_t app_bridges_publish_im(const claw_event_t *event, void *ctx)
{
    app_bridges_t *bridges = ctx;
    return claw_event_router_publish_native(bridges->router, event, NULL);
}

esp_err_t app_bridges_publish_schedule(const claw_event_t *event, void *ctx)
{
    app_bridges_t *bridges = ctx;
    return claw_event_router_publish_native(bridges->router, event, APP_ROUTER_SCHEDULER_PRINCIPAL);
}

void app_bridges_time_synced(bool had_valid_time, void *ctx)
{
    (void)had_valid_time;
    app_bridges_t *bridges = ctx;
    esp_err_t err = bridges->scheduler ? claw_scheduler_service_handle_time_sync(bridges->scheduler) : ESP_OK;
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Scheduler time rebase failed: %s", esp_err_to_name(err));
    }
}

bool app_bridges_network_ready(void *ctx)
{
    app_bridges_t *bridges = ctx;
    wifi_manager_status_t status;
    return wifi_manager_get_status(bridges->wifi, &status) == ESP_OK && status.sta_connected;
}

static cJSON *wifi_event_payload(app_bridges_t *bridges, const wifi_manager_event_t *event)
{
    cJSON *payload = cJSON_CreateObject();
    if (!payload) {
        return NULL;
    }
    bool ok;
    if (event->id == WIFI_MANAGER_EVENT_STA_CONNECTED) {
        wifi_manager_status_t status;
        ok = wifi_manager_get_status(bridges->wifi, &status) == ESP_OK &&
             cJSON_AddStringToObject(payload, "ssid", status.sta_ssid) && cJSON_AddStringToObject(payload, "ip", status.sta_ip);
    } else {
        ok = cJSON_AddNumberToObject(payload, "reason", event->reason) != NULL;
    }
    if (!ok) {
        cJSON_Delete(payload);
        payload = NULL;
    }
    return payload;
}

void app_bridges_wifi_event(const wifi_manager_event_t *event, void *ctx)
{
    app_bridges_t *bridges = ctx;
    const char *type = event->id == WIFI_MANAGER_EVENT_STA_CONNECTED ? APP_WIFI_EVENT_CONNECTED :
                       event->id == WIFI_MANAGER_EVENT_STA_DISCONNECTED ? APP_WIFI_EVENT_DISCONNECTED : NULL;
    if (!type) {
        return;
    }
    cJSON *payload = wifi_event_payload(bridges, event);
    char *text = payload ? cJSON_PrintUnformatted(payload) : NULL;
    cJSON_Delete(payload);
    esp_err_t err = text ? claw_event_router_publish_trigger(bridges->router, APP_WIFI_EVENT_SOURCE, type,
                                                             APP_WIFI_EVENT_KEY, text) : ESP_ERR_NO_MEM;
    cJSON_free(text);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Wi-Fi %s event dropped: %s", type, esp_err_to_name(err));
    }
}
