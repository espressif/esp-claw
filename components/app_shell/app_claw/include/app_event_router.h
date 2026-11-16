#pragma once
#include "claw_event_router.h"
claw_event_router_handle_t app_event_router_get(void);
esp_err_t app_event_router_create(const claw_event_router_config_t *config);
esp_err_t app_event_router_delete(uint32_t wait_ms);
// Only native application ingress may derive trusted routing from its envelope.
// Lua publishers call the router with their existing host context instead.
esp_err_t app_event_router_publish(const claw_event_t *event);
esp_err_t app_event_router_publish_trigger(const char *source, const char *type, const char *key, const char *payload);

#define APP_ROUTER_AGENT_PRINCIPAL "native-agent-egress"
#define APP_ROUTER_SCHEDULER_PRINCIPAL "native-scheduler"
esp_err_t app_event_router_publish_agent(const claw_event_t *event);
esp_err_t app_event_router_publish_schedule(const claw_event_t *event);
void app_event_router_on_result(const claw_event_t *event, const claw_event_router_result_t *result,
                                 const claw_execution_context_t *execution, void *ctx);
