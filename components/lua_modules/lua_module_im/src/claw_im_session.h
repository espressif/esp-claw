/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "agent_host.h"
#include "claw_im_catalog.h"
#include "claw_event.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief IM chat-to-session binding and input tracker handle
 *
 *        Persists channel+chat bindings to NVS, tracks pending Agent input requests, and wraps
 *        inbound IM text messages for routing.
 */
typedef struct claw_im_session_t *claw_im_session_handle_t;

/**
 * @brief Callback invoked to publish a resolved inbound IM event
 *
 * @param[in] event     Event to publish (borrowed for the call duration)
 * @param[in] user_ctx  Borrowed context configured in claw_im_session_config_t
 *
 * @return
 *       - ESP_OK  Event accepted
 *       - Others  Publish failure
 */
typedef esp_err_t (*claw_im_session_publish_fn)(const claw_event_t *event, void *user_ctx);

/**
 * @brief IM session manager configuration
 */
typedef struct {
    agent_host_handle_t agent;          /*!< Borrowed agent host handle. Required */
    claw_im_catalog_handle_t catalog;   /*!< Borrowed catalog handle; optional for ingress-only users */
    const char *bindings_namespace;     /*!< Unique NVS namespace owned by this instance (1..15 bytes). Required */
    claw_im_session_publish_fn publish; /*!< Event publisher callback. Required */
    void *publish_ctx;                  /*!< Borrowed user context passed to publish */
} claw_im_session_config_t;

/**
 * @brief Create an IM session manager and load persisted bindings from NVS
 *
 * @param[in]  config  Session manager configuration
 * @param[out] out     Created handle, NULL on failure
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, out, agent, publish, or bindings_namespace is invalid
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_INVALID_SIZE   Persisted NVS binding blob has an invalid size
 *       - ESP_ERR_INVALID_STATE  Persisted NVS binding blob header or records are corrupt
 *       - Others                 Error from NVS read
 */
esp_err_t claw_im_session_create(const claw_im_session_config_t *config, claw_im_session_handle_t *out);

/**
 * @brief Flush any dirty NVS bindings and delete the IM session manager
 *
 *        A failed dirty-state flush retains the handle for retry.
 *
 * @note Quiesce ingress and Agent callbacks before calling.
 *
 * @param[in] handle  Session manager handle, NULL is ignored
 *
 * @return
 *       - ESP_OK  On success, or handle is NULL
 *       - Others  Error from loading or flushing NVS bindings
 */
esp_err_t claw_im_session_delete(claw_im_session_handle_t handle);

/**
 * @brief Resolved Agent session and optional pending input request IDs
 */
typedef struct {
    uint32_t session_id; /*!< Resolved numeric Agent session ID */
    uint32_t request_id; /*!< Pending Agent input request ID, or 0 for ordinary input */
} claw_im_session_input_t;

/**
 * @brief Resolve an inbound IM message and publish it to the event router
 *
 *        Resolves channel+chat to global Agent session IDs, wraps ordinary Agent input as
 *        `<message channel="..." chat_id="...">...</message>`, and publishes the event.
 *        `/session` remains an unwrapped control message handled by the IM command layer and does
 *        not create an implicit session.
 *
 * @param[in] h            Session manager handle
 * @param[in] source       Event source name
 * @param[in] channel      Source IM channel name
 * @param[in] chat_id      Chat identifier
 * @param[in] persistence  Persistence mode used if a new Agent session must be created
 * @param[in] text         Inbound message text (up to 64 KiB)
 * @param[in] sender_id    Optional sender identifier; may be NULL
 * @param[in] message_id   Optional message/correlation identifier; may be NULL
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   h, source, channel, chat_id, or text is invalid
 *       - ESP_ERR_INVALID_SIZE  An identifier or wrapped text exceeds buffer limits
 *       - ESP_ERR_NO_MEM        Out of memory
 *       - Others                Error from claw_im_session_prepare_input(), NVS, or publish callback
 */
esp_err_t claw_im_session_publish_message(claw_im_session_handle_t h, const char *source, const char *channel,
                                          const char *chat_id, claw_agent_session_persistence_t persistence,
                                          const char *text, const char *sender_id, const char *message_id);

/**
 * @brief Resolve the target Agent session and pending request for an inbound IM message
 *
 *        A pending Agent input request takes precedence; otherwise returns the chat's selected
 *        session, opening or creating one as needed.
 *
 * @param[in]  h            Session manager handle
 * @param[in]  channel      Source IM channel name
 * @param[in]  chat_id      Chat identifier
 * @param[in]  persistence  Persistence mode when creating a new session
 * @param[out] out_input    Resolved session_id and request_id
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    h, channel, chat_id, or out_input is invalid
 *       - ESP_ERR_INVALID_STATE  Pending input request has no valid session_id, or NVS bindings are corrupt
 *       - ESP_ERR_NO_MEM         Cursor table full or out of memory
 *       - Others                 Error from agent_host_session_open(), agent_host_session_create(), or NVS
 */
esp_err_t claw_im_session_prepare_input(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                        claw_agent_session_persistence_t persistence,
                                        claw_im_session_input_t *out_input);

/**
 * @brief Get the currently selected session ID for a channel+chat pair
 *
 * @param[in]  h               Session manager handle
 * @param[in]  channel         IM channel name
 * @param[in]  chat_id         Chat identifier
 * @param[out] out_session_id  Selected session ID on success, 0 on failure
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h, channel, chat_id, or out_session_id is invalid
 *       - ESP_ERR_NOT_FOUND    No session is currently bound to channel+chat_id
 *       - Others               Error from NVS bindings load/flush
 */
esp_err_t claw_im_session_get_selected(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                       uint32_t *out_session_id);

/**
 * @brief Bind a channel+chat pair to a specific Agent session
 *
 *        Trusted host operation that opens the session before changing the binding and clears any
 *        pending input request on that chat.
 *
 * @param[in] h           Session manager handle
 * @param[in] channel     IM channel name
 * @param[in] chat_id     Chat identifier
 * @param[in] session_id  Non-zero numeric Agent session ID
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h, channel, or chat_id is invalid, or session_id is 0
 *       - ESP_ERR_NO_MEM       Cursor table is full or out of memory
 *       - Others               Error from agent_host_session_open() or NVS persistence
 */
esp_err_t claw_im_session_select(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                 uint32_t session_id);

/**
 * @brief Mark a session as closed and clear its pending input requests across all chats
 *
 * @param[in] h           Session manager handle
 * @param[in] session_id  Non-zero numeric Agent session ID
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h is NULL or session_id is 0
 *       - Others               Error from NVS bindings load/flush
 */
esp_err_t claw_im_session_mark_closed(claw_im_session_handle_t h, uint32_t session_id);

/**
 * @brief Remove all bindings and pending input requests referencing a deleted session
 *
 * @param[in] h           Session manager handle
 * @param[in] session_id  Non-zero numeric Agent session ID
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h is NULL or session_id is 0
 *       - Others               Error from NVS persistence
 */
esp_err_t claw_im_session_forget(claw_im_session_handle_t h, uint32_t session_id);

/**
 * @brief Record a pending Agent input request for a channel+chat pair
 *
 * @param[in] h           Session manager handle
 * @param[in] channel     IM channel name
 * @param[in] chat_id     Chat identifier
 * @param[in] session_id  Non-zero numeric Agent session ID
 * @param[in] request_id  Non-zero pending input request ID
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h, channel, or chat_id is invalid, or session_id/request_id is 0
 *       - ESP_ERR_NO_MEM       Cursor table is full or out of memory
 *       - Others               Error from NVS persistence
 */
esp_err_t claw_im_session_note_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                             uint32_t session_id, uint32_t request_id);

/**
 * @brief Look up a pending input request for an explicitly selected session without changing the chat cursor
 *
 *        Returns ESP_OK with *request_id = 0 when no matching request is pending.
 *
 * @param[in]  h           Session manager handle
 * @param[in]  channel     IM channel name
 * @param[in]  chat_id     Chat identifier
 * @param[in]  session_id  Non-zero numeric Agent session ID
 * @param[out] request_id  Matching pending request ID, or 0 if none
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h, channel, chat_id, or request_id is invalid, or session_id is 0
 *       - Others               Error from NVS bindings load/flush
 */
esp_err_t claw_im_session_get_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                            uint32_t session_id, uint32_t *request_id);

/**
 * @brief Clear one specific pending input request matching session_id and request_id
 *
 * @param[in] h           Session manager handle
 * @param[in] session_id  Non-zero numeric Agent session ID
 * @param[in] request_id  Non-zero pending input request ID
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h is NULL, or session_id or request_id is 0
 *       - Others               Error from NVS bindings load/flush
 */
esp_err_t claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t session_id, uint32_t request_id);

/**
 * @brief Clear all pending input requests belonging to a session
 *
 * @param[in] h           Session manager handle
 * @param[in] session_id  Non-zero numeric Agent session ID
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  h is NULL or session_id is 0
 *       - Others               Error from NVS bindings load/flush
 */
esp_err_t claw_im_session_clear_session_input(claw_im_session_handle_t h, uint32_t session_id);

#ifdef __cplusplus
}
#endif
