#pragma once
#include "agent_host.h"
agent_host_handle_t app_agent_service_get(void);
typedef bool (*app_agent_observer_fn)(const agent_host_event_t *event, void *ctx, esp_err_t *error);
typedef struct {
    app_agent_observer_fn observer;
    void *observer_ctx;
} app_agent_service_config_t;
esp_err_t app_agent_service_create(const app_agent_service_config_t *config);
esp_err_t app_agent_service_stop(uint32_t timeout_ms);
esp_err_t app_agent_service_delete(void);
esp_err_t app_agent_service_resolve_tool_route(void *ctx, uint32_t session_id, uint32_t turn_id,
                                               claw_agent_tool_route_cb_t callback, void *callback_ctx);

// Transient UI events. Callback borrows data and must only copy into a bounded,
// nonblocking queue. Setting NULL waits for an in-flight callback before returning.
// Callers hold app_claw_acquire() while registering/unregistering.
esp_err_t app_agent_service_set_stream_callback(agent_host_event_cb_t callback, void *ctx);
