#pragma once
#include "claw_im_gateway.h"
#include "claw_im_local.h"
#include "claw_im_wechat_qr.h"
#include "telegram_settings.h"
#include "qq_settings.h"
#include "feishu_settings.h"
#include "wechat_settings.h"
claw_im_gateway_handle_t app_im_gateway_get(void);
claw_im_local_handle_t app_im_local_get(void);
// Borrowed for the application lifetime; independent of messaging backend enablement.
claw_im_wechat_qr_handle_t app_im_wechat_qr_get(void);
esp_err_t app_im_gateway_create(claw_im_gateway_inbound_handler_fn inbound, void *ctx);
// Serial application ownership; only the selected backend is touched.
esp_err_t app_im_gateway_configure(const char *channel, const void *config, const char *attachment_root);
esp_err_t app_im_gateway_stop(uint32_t timeout_ms);
esp_err_t app_im_gateway_delete(void);
