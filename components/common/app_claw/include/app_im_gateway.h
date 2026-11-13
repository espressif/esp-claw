#pragma once
#include "claw_im_gateway.h"
claw_im_gateway_handle_t app_im_gateway_get(void);
esp_err_t app_im_gateway_create(claw_im_gateway_inbound_handler_fn inbound, void *ctx);
esp_err_t app_im_gateway_stop(uint32_t timeout_ms);
esp_err_t app_im_gateway_delete(void);
// Removed when the old Router actions switch to Lua scripts.
esp_err_t app_im_gateway_register_legacy_tools(void);
