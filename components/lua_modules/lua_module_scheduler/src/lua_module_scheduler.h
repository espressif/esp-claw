#pragma once
#include "claw_service_ref.h"
#include "claw_lua_module.h"
#include "claw_scheduler.h"
// The host retains the scheduler until all runtime jobs and module bindings are destroyed.
esp_err_t lua_module_scheduler_register(claw_lua_runtime_handle_t runtime, claw_service_ref_handle_t scheduler);
