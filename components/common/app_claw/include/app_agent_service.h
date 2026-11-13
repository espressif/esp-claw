#pragma once
#include "claw_agent_service.h"
claw_agent_service_handle_t app_agent_service_get(void);
typedef bool (*app_agent_observer_fn)(const claw_agent_service_event_t *event, void *ctx, esp_err_t *error);
typedef struct {
    app_agent_observer_fn observer;
    void *observer_ctx;
} app_agent_service_config_t;
esp_err_t app_agent_service_create(const app_agent_service_config_t *config);
esp_err_t app_agent_service_stop(uint32_t timeout_ms);
esp_err_t app_agent_service_delete(void);
esp_err_t app_agent_service_resolve_tool_route(void *ctx, uint32_t session_id, uint32_t turn_id,
                                               claw_agent_tool_route_cb_t callback, void *callback_ctx);
