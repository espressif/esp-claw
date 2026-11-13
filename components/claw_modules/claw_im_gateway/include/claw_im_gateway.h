/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_im_gateway_t *claw_im_gateway_handle_t;

typedef struct {
    const char *channel;
    const char *chat_id;
    const char *message;
    const char *message_id;
    const char *event_type;
    const char *link_url;
    const char *link_label;
} claw_im_gateway_message_t;

typedef struct {
    const char *channel;
    const char *chat_id;
    const char *path;
    const char *caption;
} claw_im_gateway_media_t;

typedef esp_err_t (*claw_im_gateway_send_message_fn)(const claw_im_gateway_message_t *message, void *user_ctx);
typedef esp_err_t (*claw_im_gateway_send_media_fn)(const claw_im_gateway_media_t *media, void *user_ctx);

typedef struct {
    bool (*is_ready)(void *user_ctx); // Optional; called outside gateway locks.
    claw_im_gateway_send_message_fn send_message;
    claw_im_gateway_send_media_fn send_image;
    claw_im_gateway_send_media_fn send_file;
} claw_im_gateway_platform_ops_t;

typedef struct {
    const char *channel;
    const claw_im_gateway_platform_ops_t *ops;
    void *user_ctx;
} claw_im_gateway_platform_config_t;

typedef struct {
    const char *source_cap;
    const char *channel;
    const char *chat_id;
    const char *sender_id;
    const char *message_id;
    const char *event_type;
    const char *content_type;
    const char *text;
    const char *payload_json;
    int64_t timestamp_ms;
} claw_im_gateway_inbound_event_t;

typedef esp_err_t (*claw_im_gateway_inbound_handler_fn)(const claw_im_gateway_inbound_event_t *event, void *user_ctx);

typedef struct {
    size_t max_platforms; // Default 8, maximum 32.
    claw_im_gateway_inbound_handler_fn inbound_handler;
    void *inbound_user_ctx;
} claw_im_gateway_config_t;
esp_err_t claw_im_gateway_create(const claw_im_gateway_config_t *config, claw_im_gateway_handle_t *out);
// Terminal admission stop, then wait for borrowed callbacks. Timeout retains handle.
esp_err_t claw_im_gateway_stop(claw_im_gateway_handle_t handle, uint32_t timeout_ms);
// Quiesce callers and unregister every borrowed backend first.
esp_err_t claw_im_gateway_delete(claw_im_gateway_handle_t handle);
// Metadata/ops are copied, user_ctx borrowed. New registrations are disabled.
// Identical registration is idempotent; replacement requires unregister first.
esp_err_t claw_im_gateway_register_platform(claw_im_gateway_handle_t handle,
                                            const claw_im_gateway_platform_config_t *config);
esp_err_t claw_im_gateway_unregister_platform(claw_im_gateway_handle_t handle, const char *channel);
esp_err_t claw_im_gateway_set_platform_enabled(claw_im_gateway_handle_t handle, const char *channel, bool enabled);
// Disable admission and wait for outstanding platform calls before stopping its resources.
esp_err_t claw_im_gateway_drain_platform(claw_im_gateway_handle_t handle, const char *channel, uint32_t timeout_ms);
bool claw_im_gateway_channel_is_available(claw_im_gateway_handle_t handle, const char *channel);
esp_err_t claw_im_gateway_send_message(claw_im_gateway_handle_t handle, const claw_im_gateway_message_t *message);
esp_err_t claw_im_gateway_send_image(claw_im_gateway_handle_t handle, const claw_im_gateway_media_t *media);
esp_err_t claw_im_gateway_send_file(claw_im_gateway_handle_t handle, const claw_im_gateway_media_t *media);
esp_err_t claw_im_gateway_publish_inbound(claw_im_gateway_handle_t handle,
                                          const claw_im_gateway_inbound_event_t *event);

#ifdef __cplusplus
}
#endif
