#pragma once
#include "claw_im_gateway.h"
#include "claw_im_local.h"
#include "claw_im_wechat_qr.h"
#include "app_claw.h"
claw_im_gateway_handle_t app_im_gateway_get(void);
claw_im_local_handle_t app_im_local_get(void);
// Borrowed for the application lifetime; independent of messaging backend enablement.
claw_im_wechat_qr_handle_t app_im_wechat_qr_get(void);
esp_err_t app_im_gateway_create(claw_im_gateway_inbound_handler_fn inbound, void *ctx);
esp_err_t app_im_gateway_configure(const app_claw_config_t *config, const char *attachment_root);
esp_err_t app_im_gateway_stop(uint32_t timeout_ms);
esp_err_t app_im_gateway_delete(void);
// Removed when the old Router actions switch to Lua scripts.
esp_err_t app_im_gateway_register_legacy_tools(void);
