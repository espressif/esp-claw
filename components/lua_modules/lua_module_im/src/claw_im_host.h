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
 * @brief IM subsystem host handle
 *
 *        Owns the IM gateway, local/Web backend, WeChat QR login, session bindings, session catalog,
 *        and the compiled platform backends. Lifecycle and apply calls must be serialized by the owner.
 *        Getters return borrowed handles that stay valid until claw_im_host_delete().
 */
typedef struct claw_im_host_t *claw_im_host_handle_t;

/**
 * @brief Trusted native event egress callback (normally the event router)
 *
 * @note Called from IM worker tasks.
 *
 * @param[in] event  Inbound event to route (borrowed for the call duration)
 * @param[in] ctx    User context configured in claw_im_host_config_t
 *
 * @return
 *       - ESP_OK  Event accepted
 *       - Others  Publish failure
 */
typedef esp_err_t (*claw_im_host_publish_fn)(const claw_event_t *event, void *ctx);

/**
 * @brief IM host creation configuration
 */
typedef struct {
    agent_host_handle_t agent;        /*!< Borrowed and observed; must outlive the host. Required */
    claw_im_host_publish_fn publish;  /*!< Native event publisher; NULL leaves inbound platform events unrouted */
    void *publish_ctx;                /*!< Borrowed until claw_im_host_delete() */
    const char *catalog_path;         /*!< Session catalog file path. Required */
    const char *attachment_root;      /*!< Inbound attachment directory (< CLAW_IM_PATH_BYTES). Required */
    size_t max_inbound_file_bytes;    /*!< Non-zero per-attachment size limit for platform backends. Required */
    claw_im_gateway_config_t gateway; /*!< Gateway limits and network gate; inbound_handler is owned by the host */
} claw_im_host_config_t;

/**
 * @brief Default IM host configuration initializer
 */
#define CLAW_IM_HOST_DEFAULT_CONFIG()                                                                                  \
    {                                                                                                                  \
        .max_inbound_file_bytes = 2 * 1024 * 1024, .gateway = CLAW_IM_GATEWAY_DEFAULT_CONFIG(),                        \
    }

/**
 * @brief Create the IM host and its core owned services
 *
 *        If initialization fails and cleanup cannot quiesce a borrowed callback, *ret_handle receives
 *        the partially initialized host handle for later host cleanup.
 *
 * @param[in]  config      IM host configuration
 * @param[out] ret_handle  Created host handle (or retained handle on failed rollback cleanup)
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   Required config fields or ret_handle are NULL/zero
 *       - ESP_ERR_INVALID_SIZE  attachment_root exceeds CLAW_IM_PATH_BYTES - 1
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - Others                Error from owned sub-object creation, observer registration, or cleanup
 */
esp_err_t claw_im_host_create(const claw_im_host_config_t *config, claw_im_host_handle_t *ret_handle);

/**
 * @brief Apply Telegram platform settings live
 *
 *        Touches only the Telegram backend. Disabled or incomplete credentials stop and free the backend.
 *
 * @param[in] handle    IM host handle
 * @param[in] settings  Telegram settings struct
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or settings is NULL, or schema validation failed
 *       - ESP_ERR_NOT_SUPPORTED  Telegram backend is not compiled in
 *       - Others                 Error from Telegram backend create/stop/start/delete
 */
esp_err_t claw_im_host_apply_telegram(claw_im_host_handle_t handle, const telegram_settings_t *settings);

/**
 * @brief Apply QQ platform settings live
 *
 *        Touches only the QQ backend. Disabled or incomplete credentials stop and free the backend.
 *
 * @param[in] handle    IM host handle
 * @param[in] settings  QQ settings struct
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or settings is NULL, schema validation failed, or qq_msg_type is invalid
 *       - ESP_ERR_NOT_SUPPORTED  QQ backend is not compiled in
 *       - Others                 Error from QQ backend create/stop/start/delete
 */
esp_err_t claw_im_host_apply_qq(claw_im_host_handle_t handle, const qq_settings_t *settings);

/**
 * @brief Apply Feishu platform settings live
 *
 *        Touches only the Feishu backend. Disabled or incomplete credentials stop and free the backend.
 *
 * @param[in] handle    IM host handle
 * @param[in] settings  Feishu settings struct
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or settings is NULL, or schema validation failed
 *       - ESP_ERR_NOT_SUPPORTED  Feishu backend is not compiled in
 *       - Others                 Error from Feishu backend create/stop/start/delete
 */
esp_err_t claw_im_host_apply_feishu(claw_im_host_handle_t handle, const feishu_settings_t *settings);

/**
 * @brief Apply WeChat platform settings live
 *
 *        Touches only the WeChat backend. Disabled or incomplete credentials stop and free the backend.
 *
 * @param[in] handle    IM host handle
 * @param[in] settings  WeChat settings struct
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or settings is NULL, or schema validation failed
 *       - ESP_ERR_NOT_SUPPORTED  WeChat backend is not compiled in
 *       - Others                 Error from WeChat backend create/stop/start/delete
 */
esp_err_t claw_im_host_apply_wechat(claw_im_host_handle_t handle, const wechat_settings_t *settings);

/**
 * @brief Get the borrowed IM gateway handle owned by the host
 *
 * @param[in] handle  IM host handle, may be NULL
 *
 * @return Borrowed gateway handle, or NULL if handle is NULL
 */
claw_im_gateway_handle_t claw_im_host_get_gateway(claw_im_host_handle_t handle);

/**
 * @brief Get the borrowed local/Web IM backend handle owned by the host
 *
 * @param[in] handle  IM host handle, may be NULL
 *
 * @return Borrowed local IM handle, or NULL if handle is NULL or local IM is not compiled in
 */
claw_im_local_handle_t claw_im_host_get_local(claw_im_host_handle_t handle);

/**
 * @brief Get the borrowed WeChat QR login handle owned by the host
 *
 * @param[in] handle  IM host handle, may be NULL
 *
 * @return Borrowed WeChat QR handle, or NULL if handle is NULL or WeChat is not compiled in
 */
claw_im_wechat_qr_handle_t claw_im_host_get_wechat_qr(claw_im_host_handle_t handle);

/**
 * @brief Get the borrowed IM session manager handle owned by the host
 *
 * @param[in] handle  IM host handle, may be NULL
 *
 * @return Borrowed session handle, or NULL if handle is NULL
 */
claw_im_session_handle_t claw_im_host_get_session(claw_im_host_handle_t handle);

/**
 * @brief Get the borrowed IM session catalog handle owned by the host
 *
 * @param[in] handle  IM host handle, may be NULL
 *
 * @return Borrowed catalog handle, or NULL if handle is NULL
 */
claw_im_catalog_handle_t claw_im_host_get_catalog(claw_im_host_handle_t handle);

/**
 * @brief Record the router delivery outcome of an Agent reply
 *
 *        An unprocessed approval/input prompt (processed == false with non-zero request_id) is withdrawn
 *        from the session input tracker before updating catalog delivery state.
 *
 * @param[in] handle      IM host handle
 * @param[in] session_id  Non-zero numeric Agent session ID
 * @param[in] request_id  Pending input request ID, or 0 if not an input request
 * @param[in] processed   True if the reply was delivered, false if delivery failed
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL or session_id is 0
 *       - Others               Error from claw_im_catalog_set_delivery()
 */
esp_err_t claw_im_host_record_delivery(claw_im_host_handle_t handle, uint32_t session_id, uint32_t request_id,
                                       bool processed);

/**
 * @brief Stop all platform ingress and drain pending sends within a shared deadline
 *
 * @param[in] handle      IM host handle
 * @param[in] timeout_ms  Shared deadline budget in milliseconds
 *
 * @return
 *       - ESP_OK               All backends and gateway stopped
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from stopping a platform backend, local IM, or gateway
 */
esp_err_t claw_im_host_stop(claw_im_host_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete the IM host and all owned sub-objects
 *
 *        On failure, remaining undeleted objects are retained in the host for retry.
 *
 * @note Requires claw_im_host_stop() and quiesced Agent callbacks before calling.
 *
 * @param[in] handle  IM host handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - Others               Error from observer removal or sub-object deletion
 */
esp_err_t claw_im_host_delete(claw_im_host_handle_t handle);

#ifdef __cplusplus
}
#endif
