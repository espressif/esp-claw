/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "agent_host.h"
#include "claw_event.h"
#include "claw_im_catalog.h"
#include "claw_im_gateway.h"
#include "claw_im_local.h"
#include "claw_im_session.h"
#include "claw_im_wechat_qr.h"
#include "feishu_settings.h"
#include "qq_settings.h"
#include "telegram_settings.h"
#include "wechat_settings.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief  Owner of the IM gateway, local/Web backend, WeChat QR login, session bindings,
 *         session catalog and the compiled platform backends
 *
 *         Lifecycle and apply calls must be serialized by the owner. Getters return borrowed
 *         handles that stay valid until delete.
 */
typedef struct claw_im_host_t *claw_im_host_handle_t;

/**
 * @brief  Trusted native event egress (normally the event router); called from IM worker tasks
 */
typedef esp_err_t (*claw_im_host_publish_fn)(const claw_event_t *event, void *ctx);

typedef struct {
    agent_host_handle_t agent;        /*!< Borrowed and observed; outlives the host */
    claw_im_host_publish_fn publish;  /*!< NULL leaves inbound platform events unrouted */
    void *publish_ctx;                /*!< Borrowed until delete */
    const char *catalog_path;         /*!< Required session catalog file */
    const char *attachment_root;      /*!< Required inbound attachment directory */
    size_t max_inbound_file_bytes;    /*!< Required per-attachment limit for platform backends */
    claw_im_gateway_config_t gateway; /*!< Gateway limits and network gate; the inbound handler is owned by the host */
} claw_im_host_config_t;

#define CLAW_IM_HOST_DEFAULT_CONFIG()                                                                                  \
    {                                                                                                                  \
        .max_inbound_file_bytes = 2 * 1024 * 1024, .gateway = CLAW_IM_GATEWAY_DEFAULT_CONFIG(),                        \
    }

esp_err_t claw_im_host_create(const claw_im_host_config_t *config, claw_im_host_handle_t *ret_handle);

/**
 * @brief  Apply one platform's settings; only that backend is touched
 *
 *         Disabled or incomplete credentials stop and free the backend. Returns
 *         ESP_ERR_NOT_SUPPORTED when the platform is not compiled in.
 */
esp_err_t claw_im_host_apply_telegram(claw_im_host_handle_t handle, const telegram_settings_t *settings);
esp_err_t claw_im_host_apply_qq(claw_im_host_handle_t handle, const qq_settings_t *settings);
esp_err_t claw_im_host_apply_feishu(claw_im_host_handle_t handle, const feishu_settings_t *settings);
esp_err_t claw_im_host_apply_wechat(claw_im_host_handle_t handle, const wechat_settings_t *settings);

claw_im_gateway_handle_t claw_im_host_get_gateway(claw_im_host_handle_t handle);
claw_im_local_handle_t claw_im_host_get_local(claw_im_host_handle_t handle);
claw_im_wechat_qr_handle_t claw_im_host_get_wechat_qr(claw_im_host_handle_t handle);
claw_im_session_handle_t claw_im_host_get_session(claw_im_host_handle_t handle);
claw_im_catalog_handle_t claw_im_host_get_catalog(claw_im_host_handle_t handle);

/**
 * @brief  Record the router outcome of an Agent reply; an unprocessed approval prompt is withdrawn
 */
esp_err_t claw_im_host_record_delivery(claw_im_host_handle_t handle, uint32_t session_id, uint32_t request_id,
                                       bool processed);

/**
 * @brief  Stop platform ingress and drain pending sends within one deadline
 */
esp_err_t claw_im_host_stop(claw_im_host_handle_t handle, uint32_t timeout_ms);

/**
 * @brief  Requires stop and quiesced Agent callbacks; failure retains the remaining objects
 */
esp_err_t claw_im_host_delete(claw_im_host_handle_t handle);

#ifdef __cplusplus
}
#endif
