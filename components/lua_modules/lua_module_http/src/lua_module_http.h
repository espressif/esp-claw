#pragma once
#include "claw_lua_module.h"
esp_err_t lua_module_http_register(claw_lua_runtime_handle_t runtime, const char *allowlist_csv);
