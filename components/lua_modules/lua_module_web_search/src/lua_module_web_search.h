#pragma once
#include "claw_lua_module.h"
typedef struct { const char *provider; const char *api_key; } lua_module_web_search_config_t;
esp_err_t lua_module_web_search_register(claw_lua_runtime_handle_t runtime, const lua_module_web_search_config_t *config);
