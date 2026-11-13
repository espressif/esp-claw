#pragma once
#include "claw_agent_service.h"
#include "claw_lua_module.h"
// Borrowed service must outlive runtime and every VM.
esp_err_t lua_module_agent_register(claw_lua_runtime_handle_t runtime, claw_agent_service_handle_t service);
