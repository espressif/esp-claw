/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdatomic.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct claw_im_gateway_t *claw_im_gateway_handle_t;
#define CLAW_IM_CHANNEL_BYTES 16
#define CLAW_IM_CHAT_BYTES 96
#define CLAW_IM_TEXT_BYTES (64 * 1024)
#define CLAW_IM_PATH_BYTES 256
#define CLAW_IM_EVENT_BYTES 32
#define CLAW_IM_CONTENT_TYPE_BYTES 24
#define CLAW_IM_LINK_URL_BYTES 1024
#define CLAW_IM_LINK_LABEL_BYTES 128
#define CLAW_IM_ERR_CANCELLED ((esp_err_t)0x7d01)

// Borrowed for one synchronous call. Providers must not retain this context.
typedef struct {
    bool (*stop_requested)(void *ctx);
    void *ctx;
    int64_t deadline_us; // Monotonic clock; zero means no caller deadline.
} claw_im_gateway_control_t;
esp_err_t claw_im_gateway_check_control(const claw_im_gateway_control_t *control);
uint32_t claw_im_gateway_remaining_ms(const claw_im_gateway_control_t *control, uint32_t maximum_ms);

typedef struct {
    const char *channel;
    const char *chat_id;
    const char *message;
    const char *message_id;
    const char *event_type;
    const char *link_url;
    const char *link_label;
    const claw_im_gateway_control_t *control;
} claw_im_gateway_message_t;

typedef struct {
    const char *channel;
    const char *chat_id;
    const char *path;
    const char *caption;
    const claw_im_gateway_control_t *control;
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
    const char *source;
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
    size_t max_platforms;      // 1..32.
    size_t max_send_requests;  // Shared synchronous/async admission, 1..128.
    size_t max_send_bytes;     // Retained send data, up to 16 MiB.
    size_t max_send_workers;   // Bounded platform concurrency, 1..16; capped by max_platforms.
    uint32_t send_stack_bytes; // Per async worker, 8..64 KiB.
    claw_im_gateway_inbound_handler_fn inbound_handler; // Optional; NULL drops inbound events.
    void *inbound_user_ctx;
    bool (*network_ready)(void *ctx); // Optional; NULL treats the network as always ready.
    void *network_ready_ctx;
} claw_im_gateway_config_t;

#define CLAW_IM_GATEWAY_DEFAULT_CONFIG()                                                                               \
    {                                                                                                                  \
        .max_platforms = 8, .max_send_requests = 16, .max_send_bytes = 256 * 1024, .max_send_workers = 4,              \
        .send_stack_bytes = 16 * 1024,                                                                                 \
    }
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
// Blocks a platform worker until the network is ready; returns false once stop is set.
bool claw_im_gateway_wait_network(claw_im_gateway_handle_t handle, const atomic_bool *stop);
esp_err_t claw_im_gateway_send_message(claw_im_gateway_handle_t handle, const claw_im_gateway_message_t *message);
// Copies message strings and the control record, borrowing control.ctx until
// completion. ESP_OK transfers one callback, which may run before return.
// Rejection does not call complete. Completion means the backend returned;
// cancellation/stop retains the request and backend lease until actual exit.
// Async sends share capacity and platform serialization with synchronous APIs.
typedef void (*claw_im_gateway_send_complete_fn)(esp_err_t result, void *ctx);
esp_err_t claw_im_gateway_send_message_async(claw_im_gateway_handle_t handle,
                                             const claw_im_gateway_message_t *message,
                                             claw_im_gateway_send_complete_fn complete, void *ctx);
// Non-queueing admission for coordinators: a busy platform returns
// ESP_ERR_NOT_FINISHED without retaining data or transferring a callback.
esp_err_t claw_im_gateway_try_send_message_async(claw_im_gateway_handle_t handle,
                                                 const claw_im_gateway_message_t *message,
                                                 claw_im_gateway_send_complete_fn complete, void *ctx);
esp_err_t claw_im_gateway_send_image(claw_im_gateway_handle_t handle, const claw_im_gateway_media_t *media);
esp_err_t claw_im_gateway_send_file(claw_im_gateway_handle_t handle, const claw_im_gateway_media_t *media);
esp_err_t claw_im_gateway_publish_inbound(claw_im_gateway_handle_t handle,
                                          const claw_im_gateway_inbound_event_t *event);

#ifdef __cplusplus
}
#endif
