#include "app_event_router.h"
#include "app_im_gateway.h"
#include "app_agent_service.h"
#include <stdlib.h>
#include <string.h>
static claw_event_router_handle_t s_router;
static esp_err_t agent_input(void *ctx, const claw_event_router_input_t *input,
                             const claw_event_router_action_context_t *action)
{
    (void)ctx;
    uint64_t id = input->session_id ? input->session_id : action->execution->session_id;
    if (!id || id > UINT32_MAX)
        return ESP_ERR_INVALID_ARG;
    const agent_host_input_control_t control = {
        .stop_requested = action->stop_requested, .stop_ctx = action->stop_ctx,
        .deadline_us = action->execution->deadline_us,
        .complete = action->complete, .complete_ctx = action->complete_ctx};
    return agent_host_session_input_async(app_agent_service_get(), action->execution, (uint32_t)id,
        input->request_id ? input->request_id : action->execution->request_id, input->text, &control);
}
static esp_err_t send_message(void *ctx, const claw_event_router_message_t *input,
                              const claw_event_router_action_context_t *action)
{
    (void)ctx;
    const claw_execution_context_t *execution = action->execution;
    const char *channel = input->channel && input->channel[0] ? input->channel : execution->channel;
    const char *chat = input->chat_id && input->chat_id[0] ? input->chat_id : execution->chat_id;
    if (!channel || !channel[0] || !chat || !chat[0])
        return ESP_ERR_INVALID_ARG;
    if ((execution->source == CLAW_EXECUTION_MODEL || execution->source == CLAW_EXECUTION_MCP) &&
        (!execution->channel || !execution->chat_id || strcmp(channel, execution->channel) ||
         strcmp(chat, execution->chat_id)))
        return ESP_ERR_NOT_ALLOWED;
    const claw_im_gateway_control_t control = {.stop_requested = action->stop_requested,
                                                .ctx = action->stop_ctx,
                                                .deadline_us = execution->deadline_us};
    const claw_im_gateway_message_t message = {
        .channel = channel, .chat_id = chat, .message = input->message, .message_id = input->message_id,
        .event_type = input->event_type, .link_url = input->link_url, .link_label = input->link_label,
        .control = &control};
    return claw_im_gateway_try_send_message_async(app_im_gateway_get(), &message, action->complete, action->complete_ctx);
}
claw_event_router_handle_t app_event_router_get(void)
{
    return s_router;
}
esp_err_t app_event_router_create(const claw_event_router_config_t *config)
{
    if (!config)
        return ESP_ERR_INVALID_ARG;
    if (s_router)
        return ESP_ERR_INVALID_STATE;
    claw_event_router_config_t native = *config;
    if (!native.im_send)
        native.im_send = send_message;
    if (!native.agent_input)
        native.agent_input = agent_input;
    return claw_event_router_create(&native, &s_router);
}
esp_err_t app_event_router_delete(uint32_t wait_ms)
{
    if (!s_router)
        return ESP_OK;
    esp_err_t err = claw_event_router_stop(s_router, wait_ms);
    if (err == ESP_OK)
        err = claw_event_router_delete(s_router);
    if (err == ESP_OK)
        s_router = NULL;
    return err;
}
static esp_err_t publish_native(const claw_event_t *event, const char *principal)
{
    if (!event)
        return ESP_ERR_INVALID_ARG;
    const claw_execution_context_t context = {
        .source = CLAW_EXECUTION_ROUTER,
        .principal = principal,
        .session_id = event->session_id,
        .request_id = event->request_id,
        .channel = event->target_channel[0] ? event->target_channel : event->source_channel,
        .chat_id = event->target_endpoint[0] ? event->target_endpoint : event->chat_id,
        .correlation_id = event->correlation_id,
        .event_lane = event->message_id[0] ? event->message_id : event->source};
    return claw_event_router_publish(s_router, event, &context);
}
esp_err_t app_event_router_publish(const claw_event_t *event)
{
    return publish_native(event, "native-event-ingress");
}
esp_err_t app_event_router_publish_agent(const claw_event_t *event)
{
    return publish_native(event, APP_ROUTER_AGENT_PRINCIPAL);
}
esp_err_t app_event_router_publish_schedule(const claw_event_t *event)
{
    return publish_native(event, APP_ROUTER_SCHEDULER_PRINCIPAL);
}
esp_err_t app_event_router_publish_trigger(const char *source, const char *type, const char *key, const char *payload)
{
    claw_event_t *event = calloc(1, sizeof(*event));
    if (!event)
        return ESP_ERR_NO_MEM;
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (!source || !type || !key || strlen(source) >= sizeof(event->source) ||
        strlen(type) >= sizeof(event->event_type) || strlen(key) >= sizeof(event->message_id))
        goto done;
    strcpy(event->source, source);
    strcpy(event->event_type, type);
    strcpy(event->message_id, key);
    strcpy(event->content_type, "trigger");
    event->session_policy = CLAW_SESSION_POLICY_TRIGGER;
    event->payload_json = (char *)payload;
    err = app_event_router_publish(event);
done:
    free(event);
    return err;
}
