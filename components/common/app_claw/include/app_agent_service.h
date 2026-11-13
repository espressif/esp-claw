#pragma once
#include "claw_agent_service.h"
claw_agent_service_handle_t app_agent_service_get(void);
esp_err_t app_agent_service_create(void);
esp_err_t app_agent_service_stop(uint32_t timeout_ms);
esp_err_t app_agent_service_delete(void);
esp_err_t app_agent_service_resolve_tool_route(void *ctx, uint32_t session_id, uint32_t turn_id,
                                               claw_agent_tool_route_cb_t callback, void *callback_ctx);
