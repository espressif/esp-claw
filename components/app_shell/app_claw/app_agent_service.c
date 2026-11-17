// Application event bridge: update IM state before publishing Agent notifications.
#include "app_im_session.h"
#include "app_agent_service.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include "cJSON.h"
#include "app_event_router.h"
#include "claw_im_session.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define PERMISSION_MESSAGE_MAX (128 * 1024)
typedef struct {
    agent_host_handle_t service;
    app_agent_service_config_t config;
    SemaphoreHandle_t stream_lock;
    agent_host_event_cb_t stream_callback;
    void *stream_ctx;
} app_agent_owner_t;
static app_agent_owner_t *s_owner;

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
static char *permission_message(const claw_agent_input_requested_event_t *request)
{
    const char *name = request->tool_call.name ? request->tool_call.name : "unknown";
    const char *args = request->tool_call.arguments_json ? request->tool_call.arguments_json : "{}";
    const char *reason = request->reason ? request->reason : "";
    if (strlen(name) > PERMISSION_MESSAGE_MAX || strlen(args) > PERMISSION_MESSAGE_MAX ||
        strlen(reason) > PERMISSION_MESSAGE_MAX)
        return NULL;
    const char *format =
        "Permission approval needed:\nTool: %s\nArguments: %s\nReason: %s\n\nReply with approval or rejection.";
    int size = snprintf(NULL, 0, format, name, args, reason);
    if (size < 0 || size > PERMISSION_MESSAGE_MAX)
        return NULL;
    char *message = malloc((size_t)size + 1);
    if (message)
        snprintf(message, (size_t)size + 1, format, name, args, reason);
    return message;
}
static esp_err_t translate(const agent_host_event_t *view, claw_event_t *event, cJSON *payload,
                           char **owned_text)
{
    const claw_agent_event_t *raw = view->event;
    const char *kind = NULL, *type = "agent_event", *content = NULL;
    bool ok = true;
    switch (raw->kind) {
    case CLAW_AGENT_EVENT_KIND_TURN_STARTED:
        kind = "turn_started";
        ok = add_counter(payload, "turn_id", raw->data.turn_started.turn_id) &&
             add_counter(payload, "source_turn_id", raw->data.turn_started.source_turn_id) &&
             add_string(payload, "origin",
                        raw->data.turn_started.origin == CLAW_AGENT_TURN_ORIGIN_USER ? "user" : "tool_call");
        break;
    case CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED: {
        const claw_agent_input_requested_event_t *r = &raw->data.input_requested;
        if (!r->request_id || r->kind != CLAW_AGENT_INPUT_REQUEST_KIND_PERMISSION_APPROVAL)
            return ESP_ERR_INVALID_ARG;
        kind = "input_requested";
        type = "out_message";
        content = "input_request";
        *owned_text = permission_message(r);
        event->text = *owned_text;
        event->request_id = r->request_id;
        ok = *owned_text && add_counter(payload, "request_id", r->request_id) &&
             add_string(payload, "input_kind", "permission_approval") &&
             add_string(payload, "tool_call_id", r->tool_call.id) &&
             add_string(payload, "tool_name", r->tool_call.name) &&
             add_string(payload, "arguments_json", r->tool_call.arguments_json) &&
             add_string(payload, "reason", r->reason);
        break;
    }
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
        kind = "output";
        type = "out_message";
        content = "text";
        event->text = (char *)view->text;
        ok = add_counter(payload, "turn_id", view->turn_id);
        break;
    case CLAW_AGENT_EVENT_KIND_TOOL_CALL:
        kind = "tool_call";
        type = "agent_stage";
        event->text = "Tool completed";
        ok = add_string(payload, "tool_call_id", raw->data.tool_call.id) &&
             add_string(payload, "tool_name", raw->data.tool_call.name) &&
             add_string(payload, "arguments_json", raw->data.tool_call.arguments_json);
        break;
    case CLAW_AGENT_EVENT_KIND_ITERATION_STARTED:
        kind = "iteration_started";
        ok = add_counter(payload, "iteration_id", raw->data.iteration.iteration_id);
        break;
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
        kind = "turn_ended";
        ok = add_counter(payload, "turn_id", raw->data.turn_ended.turn_id);
        break;
    case CLAW_AGENT_EVENT_KIND_ERROR:
        kind = "error";
        type = "out_message";
        event->text = raw->data.error.message ? raw->data.error.message : "Agent request failed";
        ok = add_string(payload, "message", event->text);
        break;
    case CLAW_AGENT_EVENT_KIND_CLOSED:
        kind = "closed";
        break;
    case CLAW_AGENT_EVENT_KIND_USAGE: {
        kind = "usage";
        const claw_agent_usage_event_t *u = &raw->data.usage;
#define USAGE(field)                                                                                                   \
    (u->field == UINT64_MAX ? cJSON_AddNullToObject(payload, #field) != NULL : add_counter(payload, #field, u->field))
        ok = USAGE(input_tokens) && USAGE(output_tokens) && USAGE(cache_read_tokens) && USAGE(cache_write_tokens);
#undef USAGE
        break;
    }
    default:
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (!ok || !add_string(payload, "kind", kind))
        return ESP_ERR_NO_MEM;
    strcpy(event->event_type, type);
    strcpy(event->content_type, content ? content : kind);
    return ESP_OK;
}
static esp_err_t agent_event(const agent_host_event_t *view, void *user_ctx)
{
    app_agent_owner_t *owner = user_ctx;
    esp_err_t observed = ESP_OK;
    if (owner->config.observer && owner->config.observer(view, owner->config.observer_ctx, &observed))
        return observed;
    if (view->kind == AGENT_HOST_RESPONDED)
        return claw_im_session_clear_input_request(app_im_session_get(), view->session_id, view->request_id);
    if (view->kind == AGENT_HOST_DELETED)
        return claw_im_session_forget(app_im_session_get(), view->session_id);
    xSemaphoreTake(owner->stream_lock, portMAX_DELAY);
    if (owner->stream_callback)
        (void)owner->stream_callback(view, owner->stream_ctx);
    xSemaphoreGive(owner->stream_lock);
    const claw_agent_event_t *raw = view->event;
#if CONFIG_APP_CLAW_AGENT_EVENT_LOG
    if (raw->kind == CLAW_AGENT_EVENT_KIND_TURN_STARTED || raw->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED ||
        raw->kind == CLAW_AGENT_EVENT_KIND_ERROR || raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED ||
        raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_CALL) {
        const char *name = "";
        const char *stage = "turn";
        if (raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED || raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_CALL) {
            name = raw->data.tool_call.name ? raw->data.tool_call.name : "";
            stage = raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED ? "tool_start" : "tool_result";
        }
        ESP_LOGI("agent_trace", "session=%" PRIu32 " turn=%" PRIu32 " kind=%d stage=%s tool=%.64s",
                 view->session_id, view->turn_id, (int)raw->kind, stage, name);
    }
#endif
    // Streaming fragments bypass routing, persistence and catalog invalidation.
    if (raw->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA || raw->kind == CLAW_AGENT_EVENT_KIND_TOOL_STARTED ||
        raw->kind == CLAW_AGENT_EVENT_KIND_CANCELLED || raw->kind == CLAW_AGENT_EVENT_KIND_INTERRUPTED)
        return ESP_OK;
    if (raw->kind == CLAW_AGENT_EVENT_KIND_TURN_ENDED)
        (void)claw_im_session_clear_session_input(app_im_session_get(), view->session_id);
    if (raw->kind == CLAW_AGENT_EVENT_KIND_CLOSED)
        (void)claw_im_session_mark_closed(app_im_session_get(), view->session_id);
    claw_event_t *event = calloc(1, sizeof(*event));
    cJSON *payload = cJSON_CreateObject();
    char *owned_text = NULL, *json = NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    bool tracked = false;
    if (!event || !payload)
        goto done;
    err = translate(view, event, payload, &owned_text);
    if (err != ESP_OK)
        goto done;
    strcpy(event->source, "agent");
    event->session_id = view->session_id;
    event->session_policy = CLAW_SESSION_POLICY_CHAT;
    struct timeval now;
    gettimeofday(&now, NULL);
    event->timestamp_ms = (int64_t)now.tv_sec * 1000 + now.tv_usec / 1000;
    snprintf(event->event_id, sizeof(event->event_id), "agent-%" PRIu32 "-%" PRId64, view->session_id,
             esp_timer_get_time());
    if (view->route) {
        // Service rejects oversized routes. Router channel has a smaller bound.
        if (strlen(view->route->channel) >= sizeof(event->target_channel)) {
            err = ESP_ERR_INVALID_SIZE;
            goto done;
        }
        strlcpy(event->source_channel, view->route->channel, sizeof(event->source_channel));
        strlcpy(event->target_channel, view->route->channel, sizeof(event->target_channel));
        strlcpy(event->chat_id, view->route->chat_id, sizeof(event->chat_id));
        strlcpy(event->target_endpoint, view->route->chat_id, sizeof(event->target_endpoint));
        strlcpy(event->correlation_id, view->route->correlation_id, sizeof(event->correlation_id));
    }
    json = cJSON_PrintUnformatted(payload);
    if (!json) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    event->payload_json = json;
    if (raw->kind == CLAW_AGENT_EVENT_KIND_INPUT_REQUESTED && event->target_channel[0] && event->target_endpoint[0]) {
        err = claw_im_session_note_input_request(app_im_session_get(), event->target_channel, event->target_endpoint,
                                                 view->session_id, event->request_id);
        if (err != ESP_OK)
            goto done;
        tracked = true;
    }
    err = app_event_router_publish_agent(event);
    if (err != ESP_OK && tracked)
        (void)claw_im_session_clear_input_request(app_im_session_get(), view->session_id, event->request_id);
done:
    if (raw->kind != CLAW_AGENT_EVENT_KIND_OUTPUT_END)
        claw_im_catalog_notify(app_im_catalog_get());
    cJSON_Delete(payload);
    free(json);
    free(owned_text);
    free(event);
    if (raw->kind == CLAW_AGENT_EVENT_KIND_OUTPUT_END && (err == CLAW_LUA_ERR_BUSY || err == ESP_ERR_NO_MEM))
        return ESP_ERR_NOT_FINISHED;
    return err;
}
agent_host_handle_t app_agent_service_get(void)
{
    return s_owner ? s_owner->service : NULL;
}

esp_err_t app_agent_service_resolve_tool_route(void *ctx, uint32_t session_id, uint32_t turn_id,
                                               claw_agent_tool_route_cb_t callback, void *callback_ctx)
{
    return agent_host_resolve_route(ctx, session_id, turn_id, callback, callback_ctx);
}
esp_err_t app_agent_service_create(const app_agent_service_config_t *config)
{
    if (s_owner)
        return ESP_ERR_INVALID_STATE;
    app_agent_owner_t *owner = calloc(1, sizeof(*owner));
    if (!owner)
        return ESP_ERR_NO_MEM;
    if (config)
        owner->config = *config;
    owner->stream_lock = xSemaphoreCreateMutex();
    if (!owner->stream_lock) {
        free(owner);
        return ESP_ERR_NO_MEM;
    }
    const agent_host_config_t native = {.on_event = agent_event, .user_ctx = owner, .emit_output_deltas = true};
    esp_err_t err = agent_host_create(&native, &owner->service);
    if (err == ESP_OK)
        s_owner = owner;
    else {
        vSemaphoreDelete(owner->stream_lock);
        free(owner);
    }
    return err;
}
esp_err_t app_agent_service_stop(uint32_t timeout_ms)
{
    return s_owner ? agent_host_stop(s_owner->service, timeout_ms) : ESP_OK;
}
esp_err_t app_agent_service_delete(void)
{
    if (!s_owner)
        return ESP_OK;
    esp_err_t err = agent_host_delete(s_owner->service);
    if (err == ESP_OK) {
        vSemaphoreDelete(s_owner->stream_lock);
        free(s_owner);
        s_owner = NULL;
    }
    return err;
}

esp_err_t app_agent_service_set_stream_callback(agent_host_event_cb_t callback, void *ctx)
{
    if (!s_owner)
        return ESP_ERR_INVALID_STATE;
    xSemaphoreTake(s_owner->stream_lock, portMAX_DELAY);
    s_owner->stream_callback = callback;
    s_owner->stream_ctx = ctx;
    xSemaphoreGive(s_owner->stream_lock);
    return ESP_OK;
}
