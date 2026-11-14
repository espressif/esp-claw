#pragma once
#include "claw_lua_runtime.h"
// Borrowed runtime must remain alive until the console is stopped/unregistered.
esp_err_t register_lua(claw_lua_runtime_handle_t runtime);
