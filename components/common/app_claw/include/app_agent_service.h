#pragma once
#include "claw_agent_service.h"
claw_agent_service_handle_t app_agent_service_get(void);
esp_err_t app_agent_service_create(void);
esp_err_t app_agent_service_stop(uint32_t timeout_ms);
esp_err_t app_agent_service_delete(void);
