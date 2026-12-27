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

/**
 * @brief Unified IM gateway handle
 *
 *        Dispatches outbound messages and media across registered platform backends with bounded
 *        admission and callback leases, and routes inbound events to a single handler.
 */
typedef struct claw_im_gateway_t *claw_im_gateway_handle_t;

/**
 * @brief Maximum buffer size in bytes for channel names, including NUL terminator
 */
#define CLAW_IM_CHANNEL_BYTES 16

/**
 * @brief Maximum buffer size in bytes for chat, sender, and message IDs, including NUL terminator
 */
#define CLAW_IM_CHAT_BYTES 96

/**
 * @brief Maximum byte length for message text, captions, and payload JSON (excluding NUL terminator)
 */
#define CLAW_IM_TEXT_BYTES (64 * 1024)

/**
 * @brief Maximum buffer size in bytes for media file paths, including NUL terminator
 */
#define CLAW_IM_PATH_BYTES 256

/**
 * @brief Maximum buffer size in bytes for event source and type strings, including NUL terminator
 */
#define CLAW_IM_EVENT_BYTES 32

/**
 * @brief Maximum buffer size in bytes for content type strings, including NUL terminator
 */
#define CLAW_IM_CONTENT_TYPE_BYTES 24

/**
 * @brief Maximum buffer size in bytes for link URL strings, including NUL terminator
 */
#define CLAW_IM_LINK_URL_BYTES 1024

/**
 * @brief Maximum buffer size in bytes for link label strings, including NUL terminator
 */
#define CLAW_IM_LINK_LABEL_BYTES 128

/**
 * @brief Error code returned when a send operation is cancelled via control or gateway shutdown
 */
#define CLAW_IM_ERR_CANCELLED ((esp_err_t)0x7d01)

/**
 * @brief Cooperative cancellation and deadline control for one outbound call
 *
 *        Borrowed for one synchronous call; providers must not retain this context.
 */
typedef struct {
    bool (*stop_requested)(void *ctx); /*!< Optional callback returning true when the caller requests cancellation */
    void *ctx;                         /*!< Borrowed user context passed to stop_requested */
    int64_t deadline_us;               /*!< Monotonic esp_timer_get_time() deadline in microseconds; 0 means no deadline */
} claw_im_gateway_control_t;

/**
 * @brief Check whether a control context has timed out or been cancelled
 *
 * @param[in] control  Optional control context; NULL always succeeds
 *
 * @return
 *       - ESP_OK                 Not cancelled and deadline not reached
 *       - ESP_ERR_TIMEOUT        Monotonic time reached or passed control->deadline_us
 *       - CLAW_IM_ERR_CANCELLED  control->stop_requested() returned true
 */
esp_err_t claw_im_gateway_check_control(const claw_im_gateway_control_t *control);

/**
 * @brief Compute remaining milliseconds allowed by a control context
 *
 * @param[in] control     Optional control context; NULL returns maximum_ms
 * @param[in] maximum_ms  Upper bound on returned milliseconds
 *
 * @return Remaining milliseconds capped at maximum_ms, or 0 if cancelled or expired
 */
uint32_t claw_im_gateway_remaining_ms(const claw_im_gateway_control_t *control, uint32_t maximum_ms);

/**
 * @brief Outbound text message request
 */
typedef struct {
    const char *channel;                      /*!< Target channel name (< CLAW_IM_CHANNEL_BYTES). Required */
    const char *chat_id;                      /*!< Target chat ID (< CLAW_IM_CHAT_BYTES). Required */
    uint32_t session_id;                    /*!< Originating session, zero for unbound deliveries */
    uint32_t approval_request;              /*!< Trusted button binding, zero for ordinary messages */
    bool agent_output;                      /*!< Unmodified native Agent output bound to its original session */
    const char *message;                      /*!< Non-empty message text (<= CLAW_IM_TEXT_BYTES). Required */
    const char *message_id;                   /*!< Optional reply or correlation message ID (< CLAW_IM_CHAT_BYTES) */
    const char *event_type;                   /*!< Optional event type hint (< CLAW_IM_EVENT_BYTES) */
    const char *link_url;                     /*!< Optional attached link URL (< CLAW_IM_LINK_URL_BYTES) */
    const char *link_label;                   /*!< Optional attached link label (< CLAW_IM_LINK_LABEL_BYTES) */
    const claw_im_gateway_control_t *control; /*!< Optional cancellation and deadline control */
} claw_im_gateway_message_t;

// Native callback data is never parsed from a user's chat message.
#define CLAW_IM_APPROVAL_EVENT "approval_button"
#define CLAW_IM_APPROVAL_BYTES 32

/** @brief Encode one device-issued button binding for Telegram or Feishu. */
void claw_im_approval_button(const claw_im_gateway_message_t *message, bool allow, char out[CLAW_IM_APPROVAL_BYTES]);

/**
 * @brief Outbound image or file media request
 */
typedef struct {
    const char *channel;                      /*!< Target channel name (< CLAW_IM_CHANNEL_BYTES). Required */
    const char *chat_id;                      /*!< Target chat ID (< CLAW_IM_CHAT_BYTES). Required */
    const char *path;                         /*!< Local file path (< CLAW_IM_PATH_BYTES). Required */
    const char *caption;                      /*!< Optional media caption (<= CLAW_IM_TEXT_BYTES) */
    const claw_im_gateway_control_t *control; /*!< Optional cancellation and deadline control */
} claw_im_gateway_media_t;

/**
 * @brief Platform backend callback for sending a text message
 *
 * @param[in] message   Message descriptor borrowed for the call duration
 * @param[in] user_ctx  Borrowed platform context registered with the gateway
 *
 * @return
 *       - ESP_OK  Message delivered
 *       - Others  Backend delivery failure
 */
typedef esp_err_t (*claw_im_gateway_send_message_fn)(const claw_im_gateway_message_t *message, void *user_ctx);

/**
 * @brief Platform backend callback for sending an image or file
 *
 * @param[in] media     Media descriptor borrowed for the call duration
 * @param[in] user_ctx  Borrowed platform context registered with the gateway
 *
 * @return
 *       - ESP_OK  Media delivered
 *       - Others  Backend delivery failure
 */
typedef esp_err_t (*claw_im_gateway_send_media_fn)(const claw_im_gateway_media_t *media, void *user_ctx);

/**
 * @brief Platform backend operation table
 */
typedef struct {
    bool (*is_ready)(void *user_ctx);             /*!< Optional readiness probe; called outside gateway locks */
    claw_im_gateway_send_message_fn send_message; /*!< Text message sender. Required */
    claw_im_gateway_send_media_fn send_image;     /*!< Optional image sender */
    claw_im_gateway_send_media_fn send_file;      /*!< Optional file sender */
} claw_im_gateway_platform_ops_t;

/**
 * @brief Platform backend registration parameters
 */
typedef struct {
    const char *channel;                       /*!< Unique channel identifier (< CLAW_IM_CHANNEL_BYTES). Required */
    const claw_im_gateway_platform_ops_t *ops; /*!< Operation table, copied on registration. Required */
    void *user_ctx;                            /*!< Borrowed backend context passed to ops callbacks */
} claw_im_gateway_platform_config_t;

/**
 * @brief Inbound platform event passed to the gateway inbound handler
 */
typedef struct {
    const char *source;       /*!< Event source label (< CLAW_IM_EVENT_BYTES). Required */
    const char *channel;      /*!< Registered channel name (< CLAW_IM_CHANNEL_BYTES). Required */
    const char *chat_id;      /*!< Chat identifier (< CLAW_IM_CHAT_BYTES). Required */
    const char *sender_id;    /*!< Optional sender identifier (< CLAW_IM_CHAT_BYTES) */
    const char *message_id;   /*!< Message identifier (< CLAW_IM_CHAT_BYTES). Required */
    const char *event_type;   /*!< Optional event type (< CLAW_IM_EVENT_BYTES) */
    const char *content_type; /*!< Optional content type (< CLAW_IM_CONTENT_TYPE_BYTES) */
    const char *text;         /*!< Optional text payload (<= CLAW_IM_TEXT_BYTES) */
    const char *payload_json; /*!< Optional JSON payload (<= CLAW_IM_TEXT_BYTES) */
    int64_t timestamp_ms;     /*!< Event timestamp in milliseconds; 0 lets the consumer assign one */
} claw_im_gateway_inbound_event_t;

/**
 * @brief Callback invoked by the gateway for each published inbound platform event
 *
 * @param[in] event     Inbound event descriptor borrowed for the call duration
 * @param[in] user_ctx  Borrowed context configured in claw_im_gateway_config_t
 *
 * @return
 *       - ESP_OK  Event accepted
 *       - Others  Inbound handling failure
 */
typedef esp_err_t (*claw_im_gateway_inbound_handler_fn)(const claw_im_gateway_inbound_event_t *event, void *user_ctx);

/**
 * @brief IM gateway configuration
 */
typedef struct {
    size_t max_platforms;                               /*!< Platform registry capacity (1..32) */
    size_t max_send_requests;                           /*!< Shared synchronous/async send admission limit (1..128) */
    size_t max_send_bytes;                              /*!< Retained send payload budget in bytes (1..16 MiB) */
    size_t max_send_workers;                            /*!< Async worker concurrency limit (1..16; capped by max_platforms) */
    uint32_t send_stack_bytes;                          /*!< Stack size per async worker task in bytes (8..64 KiB) */
    claw_im_gateway_inbound_handler_fn inbound_handler; /*!< Optional inbound event handler; NULL rejects inbound publishes */
    void *inbound_user_ctx;                             /*!< Borrowed user context passed to inbound_handler */
    bool (*network_ready)(void *ctx);                   /*!< Optional network readiness probe; NULL treats network as always ready */
    void *network_ready_ctx;                            /*!< Borrowed user context passed to network_ready */
} claw_im_gateway_config_t;

/**
 * @brief Default IM gateway configuration initializer
 */
#define CLAW_IM_GATEWAY_DEFAULT_CONFIG()                                                                               \
    {                                                                                                                  \
        .max_platforms = 8, .max_send_requests = 16, .max_send_bytes = 256 * 1024, .max_send_workers = 4,              \
        .send_stack_bytes = 16 * 1024,                                                                                 \
    }

/**
 * @brief Create an IM gateway instance
 *
 * @param[in]  config  Gateway configuration, copied by the object
 * @param[out] out     Created gateway handle, NULL on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  config or out is NULL, or configured limits are out of range
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t claw_im_gateway_create(const claw_im_gateway_config_t *config, claw_im_gateway_handle_t *out);

/**
 * @brief Stop gateway admission and wait for active callbacks and async workers to finish
 *
 *        Admission stop is terminal. On timeout, the handle is retained for a later retry.
 *
 * @note Must not be called reentrantly from inside a gateway callback.
 *
 * @param[in] handle      Gateway handle
 * @param[in] timeout_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK                 Stopped and drained
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from inside a gateway callback
 *       - ESP_ERR_TIMEOUT        Active leases or async workers did not finish before timeout_ms
 */
esp_err_t claw_im_gateway_stop(claw_im_gateway_handle_t handle, uint32_t timeout_ms);

/**
 * @brief Delete a stopped IM gateway instance
 *
 * @note Quiesce callers, stop the gateway, and unregister every borrowed backend before deleting.
 *
 * @param[in] handle  Gateway handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Gateway is not stopped, workers/requests remain, or platforms are still registered
 */
esp_err_t claw_im_gateway_delete(claw_im_gateway_handle_t handle);

/**
 * @brief Register a platform backend with the gateway
 *
 *        Metadata and ops are copied; user_ctx is borrowed. New registrations start disabled.
 *        An identical re-registration is idempotent; replacing an existing backend requires unregistering first.
 *
 * @param[in] handle  Gateway handle
 * @param[in] config  Platform registration parameters
 *
 * @return
 *       - ESP_OK                 Registered, or identical registration already exists
 *       - ESP_ERR_INVALID_ARG    handle, config, channel, ops, or ops->send_message is invalid
 *       - ESP_ERR_INVALID_STATE  Gateway is stopping, or channel is already registered with different ops/context
 *       - ESP_ERR_NO_MEM         Platform registry is full
 */
esp_err_t claw_im_gateway_register_platform(claw_im_gateway_handle_t handle,
                                            const claw_im_gateway_platform_config_t *config);

/**
 * @brief Unregister a platform backend from the gateway
 *
 * @param[in] handle   Gateway handle
 * @param[in] channel  Channel name to unregister
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL or channel is invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Platform still has active callback leases
 */
esp_err_t claw_im_gateway_unregister_platform(claw_im_gateway_handle_t handle, const char *channel);

/**
 * @brief Enable or disable admission for a registered platform backend
 *
 * @param[in] handle   Gateway handle
 * @param[in] channel  Registered channel name
 * @param[in] enabled  True to enable admission, false to disable
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL or channel is invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Enabling while gateway is stopping
 */
esp_err_t claw_im_gateway_set_platform_enabled(claw_im_gateway_handle_t handle, const char *channel, bool enabled);

/**
 * @brief Disable admission for a platform and wait for its outstanding calls to complete
 *
 *        Call before stopping or freeing platform-owned resources.
 *
 * @note Must not be called reentrantly from inside a gateway callback.
 *
 * @param[in] handle      Gateway handle
 * @param[in] channel     Registered channel name
 * @param[in] timeout_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK                 Platform disabled and idle
 *       - ESP_ERR_INVALID_ARG    handle is NULL or channel is invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Called from inside a gateway callback
 *       - ESP_ERR_TIMEOUT        Outstanding platform leases did not finish before timeout_ms
 */
esp_err_t claw_im_gateway_drain_platform(claw_im_gateway_handle_t handle, const char *channel, uint32_t timeout_ms);

/**
 * @brief Check whether a channel is registered, enabled, and reports ready
 *
 * @param[in] handle   Gateway handle
 * @param[in] channel  Channel name
 *
 * @return
 *       - true   Channel is registered, enabled, gateway is not stopping, and is_ready() passed (or is NULL)
 *       - false  Otherwise
 */
bool claw_im_gateway_channel_is_available(claw_im_gateway_handle_t handle, const char *channel);

/**
 * @brief Block a platform worker until the network is ready or stop is signaled
 *
 * @param[in] handle  Gateway handle
 * @param[in] stop    Atomic stop flag polled while waiting
 *
 * @return
 *       - true   Network is ready and stop is still false
 *       - false  stop became true before or when the check completed
 */
bool claw_im_gateway_wait_network(claw_im_gateway_handle_t handle, const atomic_bool *stop);

/**
 * @brief Synchronously send a text message through a platform backend
 *
 * @param[in] handle   Gateway handle
 * @param[in] message  Outbound message descriptor
 *
 * @return
 *       - ESP_OK                 Message sent
 *       - ESP_ERR_INVALID_ARG    handle or message fields are invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Gateway stopping, platform disabled/busy, or backend not ready
 *       - ESP_ERR_NO_MEM         Send request or byte admission budget exceeded
 *       - ESP_ERR_TIMEOUT        Control deadline expired
 *       - CLAW_IM_ERR_CANCELLED  Control requested cancellation
 *       - Others                 Error returned by backend send_message()
 */
esp_err_t claw_im_gateway_send_message(claw_im_gateway_handle_t handle, const claw_im_gateway_message_t *message);

/**
 * @brief Completion callback invoked when an asynchronous send finishes
 *
 * @param[in] result  Delivery result (ESP_OK, CLAW_IM_ERR_CANCELLED, ESP_ERR_TIMEOUT, ESP_ERR_INVALID_STATE, or backend error)
 * @param[in] ctx     User context passed to claw_im_gateway_send_message_async() or claw_im_gateway_try_send_message_async()
 */
typedef void (*claw_im_gateway_send_complete_fn)(esp_err_t result, void *ctx);

/**
 * @brief Enqueue a text message for asynchronous delivery
 *
 *        Copies message strings and the control record, borrowing control->ctx until completion.
 *        Returning ESP_OK transfers ownership of exactly one completion callback, which may run before return;
 *        rejection never invokes complete. Completion means the backend returned; cancellation or stop retains
 *        the request and backend lease until the backend exits. Async sends share admission capacity and
 *        per-platform serialization with synchronous APIs.
 *
 * @param[in] handle    Gateway handle
 * @param[in] message   Outbound message descriptor
 * @param[in] complete  Completion callback. Required
 * @param[in] ctx       User context passed to complete
 *
 * @return
 *       - ESP_OK                 Enqueued; complete will be invoked once
 *       - ESP_ERR_INVALID_ARG    handle, complete, or message fields are invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Gateway is stopping or platform is disabled
 *       - ESP_ERR_NO_MEM         Admission budget exceeded, out of memory, or no worker could be spawned
 *       - ESP_ERR_TIMEOUT        Control deadline already expired
 *       - CLAW_IM_ERR_CANCELLED  Control already requested cancellation
 */
esp_err_t claw_im_gateway_send_message_async(claw_im_gateway_handle_t handle,
                                             const claw_im_gateway_message_t *message,
                                             claw_im_gateway_send_complete_fn complete, void *ctx);

/**
 * @brief Non-queueing asynchronous send for coordinators
 *
 *        Same ownership and lifecycle contract as claw_im_gateway_send_message_async(), except a busy platform
 *        returns ESP_ERR_NOT_FINISHED immediately without retaining data or invoking complete.
 *
 * @param[in] handle    Gateway handle
 * @param[in] message   Outbound message descriptor
 * @param[in] complete  Completion callback. Required
 * @param[in] ctx       User context passed to complete
 *
 * @return
 *       - ESP_OK                 Enqueued; complete will be invoked once
 *       - ESP_ERR_NOT_FINISHED   Target platform already has an active or queued send
 *       - ESP_ERR_INVALID_ARG    handle, complete, or message fields are invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Gateway is stopping or platform is disabled
 *       - ESP_ERR_NO_MEM         Admission budget exceeded, out of memory, or no worker could be spawned
 *       - ESP_ERR_TIMEOUT        Control deadline already expired
 *       - CLAW_IM_ERR_CANCELLED  Control already requested cancellation
 */
esp_err_t claw_im_gateway_try_send_message_async(claw_im_gateway_handle_t handle,
                                                 const claw_im_gateway_message_t *message,
                                                 claw_im_gateway_send_complete_fn complete, void *ctx);

/**
 * @brief Synchronously send an image through a platform backend
 *
 * @param[in] handle  Gateway handle
 * @param[in] media   Outbound image descriptor
 *
 * @return
 *       - ESP_OK                 Image sent
 *       - ESP_ERR_INVALID_ARG    handle or media fields are invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Gateway stopping, platform disabled/busy, or backend not ready
 *       - ESP_ERR_NOT_SUPPORTED  Backend does not implement send_image
 *       - ESP_ERR_NO_MEM         Send request or byte admission budget exceeded
 *       - ESP_ERR_TIMEOUT        Control deadline expired
 *       - CLAW_IM_ERR_CANCELLED  Control requested cancellation
 *       - Others                 Error returned by backend send_image()
 */
esp_err_t claw_im_gateway_send_image(claw_im_gateway_handle_t handle, const claw_im_gateway_media_t *media);

/**
 * @brief Synchronously send a file through a platform backend
 *
 * @param[in] handle  Gateway handle
 * @param[in] media   Outbound file descriptor
 *
 * @return
 *       - ESP_OK                 File sent
 *       - ESP_ERR_INVALID_ARG    handle or media fields are invalid
 *       - ESP_ERR_NOT_FOUND      Channel is not registered
 *       - ESP_ERR_INVALID_STATE  Gateway stopping, platform disabled/busy, or backend not ready
 *       - ESP_ERR_NOT_SUPPORTED  Backend does not implement send_file
 *       - ESP_ERR_NO_MEM         Send request or byte admission budget exceeded
 *       - ESP_ERR_TIMEOUT        Control deadline expired
 *       - CLAW_IM_ERR_CANCELLED  Control requested cancellation
 *       - Others                 Error returned by backend send_file()
 */
esp_err_t claw_im_gateway_send_file(claw_im_gateway_handle_t handle, const claw_im_gateway_media_t *media);

/**
 * @brief Publish an inbound platform event to the gateway's inbound handler
 *
 * @param[in] handle  Gateway handle
 * @param[in] event   Inbound event descriptor
 *
 * @return
 *       - ESP_OK                 Event handled
 *       - ESP_ERR_INVALID_ARG    handle or event fields are invalid
 *       - ESP_ERR_NOT_FOUND      event->channel is not registered
 *       - ESP_ERR_INVALID_STATE  Gateway stopping, platform disabled, or no inbound_handler configured
 *       - Others                 Error returned by inbound_handler()
 */
esp_err_t claw_im_gateway_publish_inbound(claw_im_gateway_handle_t handle,
                                          const claw_im_gateway_inbound_event_t *event);

#ifdef __cplusplus
}
#endif
