#pragma once
#include "agent_host.h"
#include "claw_lua_module.h"
// Borrowed service must outlive runtime and every VM.
esp_err_t lua_module_agent_register(claw_lua_runtime_handle_t runtime, agent_host_handle_t service);
