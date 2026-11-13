#include "app_event_router.h"
#include <stdlib.h>
#include <string.h>
static claw_event_router_handle_t s_router;
claw_event_router_handle_t app_event_router_get(void)
{
    return s_router;
}
esp_err_t app_event_router_create(const claw_event_router_config_t *config)
{
    return s_router ? ESP_ERR_INVALID_STATE : claw_event_router_create(config, &s_router);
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
esp_err_t app_event_router_publish(const claw_event_t *event)
{
    if (!event)
        return ESP_ERR_INVALID_ARG;
    const claw_execution_context_t context = {
        .source = CLAW_EXECUTION_ROUTER,
        .principal = "native-event-ingress",
        .session_id = event->session_id,
        .request_id = event->request_id,
        .channel = event->target_channel[0] ? event->target_channel : event->source_channel,
        .chat_id = event->target_endpoint[0] ? event->target_endpoint : event->chat_id,
        .correlation_id = event->correlation_id};
    return claw_event_router_publish(s_router, event, &context);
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
