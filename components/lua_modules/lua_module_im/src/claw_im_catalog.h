/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "agent_host.h"
#include "claw_event.h"
#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Buffer size in bytes for public session ID strings (32 hex chars plus NUL)
 */
#define CLAW_SESSION_PUBLIC_ID_SIZE 33

/**
 * @brief Buffer size in bytes for session title strings, including NUL terminator
 */
#define CLAW_SESSION_TITLE_SIZE 97

/**
 * @brief Public metadata snapshot for one IM session catalog entry
 */
typedef struct {
    char id[CLAW_SESSION_PUBLIC_ID_SIZE]; /*!< Opaque 32-char public session identifier */
    uint32_t session_id;                  /*!< Internal numeric Agent session ID */
    char channel[32];                     /*!< Source IM channel name */
    char chat_id[96];                     /*!< Channel-specific chat identifier */
    char alias[33];                       /*!< Display alias derived from session ID */
    char title[CLAW_SESSION_TITLE_SIZE];  /*!< User-visible session title */
    char delivery_state[16];              /*!< Last delivery state string (e.g. "processed", "failed") */
    uint32_t agent_id;                    /*!< Reserved agent identifier */
    uint64_t activity;                    /*!< Monotonic activity sequence number for ordering */
} claw_im_session_info_t;

/**
 * @brief IM session catalog handle
 *
 *        Stores transport metadata only; Rust owns session lifecycle and transcripts.
 *        Calls serialize on the object mutex; destroy only after stopping all callers.
 */
typedef struct claw_im_catalog_t *claw_im_catalog_handle_t;

/**
 * @brief Callback used to publish Web/catalog session input into the native event pipeline
 *
 * @param[in] event  Populated inbound message event (borrowed for the call duration)
 * @param[in] ctx    User context configured in claw_im_catalog_config_t
 *
 * @return
 *       - ESP_OK  Event accepted
 *       - Others  Publish failure
 */
typedef esp_err_t (*claw_im_catalog_publish_fn)(const claw_event_t *event, void *ctx);

/**
 * @brief IM session catalog configuration
 */
typedef struct {
    const char *path;                        /*!< Persistence file path for the JSON catalog (< 256 bytes). Required */
    agent_host_handle_t agent;               /*!< Borrowed agent host handle. Required */
    claw_im_catalog_publish_fn publish_input; /*!< Borrowed callback using the same native ingress as platform IM; optional */
    void *publish_ctx;                       /*!< Borrowed user context passed to publish_input */
} claw_im_catalog_config_t;

/**
 * @brief Create an IM session catalog and load existing metadata from disk
 *
 * @param[in]  config      Catalog configuration
 * @param[out] ret_handle  Created catalog handle, NULL on failure
 *
 * @return
 *       - ESP_OK                    On success
 *       - ESP_ERR_INVALID_ARG       config, config->agent, config->path, or ret_handle is NULL
 *       - ESP_ERR_INVALID_SIZE      path is too long or catalog file exceeds size limit
 *       - ESP_ERR_INVALID_RESPONSE  Stored catalog JSON is malformed or exceeds item limit
 *       - ESP_ERR_NO_MEM            Out of memory
 *       - ESP_FAIL                  Failed to open or read an existing catalog file
 */
esp_err_t claw_im_catalog_create(const claw_im_catalog_config_t *config, claw_im_catalog_handle_t *ret_handle);

/**
 * @brief Flush pending metadata and delete an IM session catalog
 *
 *        A failed dirty-state flush retains the object for retry.
 *
 * @note Quiesce all callers before calling this function.
 *
 * @param[in] handle  Catalog handle, NULL is ignored
 *
 * @return
 *       - ESP_OK          On success, or handle is NULL
 *       - ESP_ERR_NO_MEM  Out of memory serializing dirty catalog
 *       - Others          Error from atomic file write while flushing dirty state
 */
esp_err_t claw_im_catalog_delete(claw_im_catalog_handle_t handle);

/**
 * @brief Record activity for a session, creating a catalog entry if absent
 *
 *        Populates an empty title from text (UTF-8 safe truncation), increments activity order,
 *        persists the catalog, and notifies the change callback on success.
 *
 * @param[in] handle      Catalog handle
 * @param[in] session_id  Non-zero numeric Agent session ID
 * @param[in] channel     Source channel name
 * @param[in] chat_id     Chat identifier
 * @param[in] text        Optional message text used to seed an empty title; may be NULL
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    session_id is 0, or channel or chat_id is NULL
 *       - ESP_ERR_INVALID_STATE  handle is NULL or catalog is uninitialized
 *       - ESP_ERR_INVALID_SIZE   Activity counter reached maximum exact JSON integer
 *       - ESP_ERR_NO_MEM         Out of memory or catalog reached maximum item capacity
 *       - Others                 Error from atomic file write
 */
esp_err_t claw_im_catalog_note(claw_im_catalog_handle_t handle, uint32_t session_id, const char *channel, const char *chat_id, const char *text);

/**
 * @brief List live sessions ordered by descending activity as JSON
 *
 *        Filters catalog entries against active sessions in agent_host and optional channel filter.
 *
 * @note The caller owns *out and must free it with cJSON_Delete().
 *
 * @param[in]  handle   Catalog handle
 * @param[in]  channel  Optional channel filter; NULL, empty, or "all" matches all channels
 * @param[in]  offset   Starting index into the sorted session list
 * @param[in]  limit    Maximum number of entries to return (1..50)
 * @param[out] out      Allocated cJSON response object containing `items`, `has_more`, and `next_cursor`
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    out is NULL, or limit is 0 or greater than 50
 *       - ESP_ERR_INVALID_STATE  handle is NULL or catalog is uninitialized
 *       - ESP_ERR_INVALID_SIZE   Live session count exceeds catalog capacity
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from agent_host_session_list() or dirty catalog flush
 */
esp_err_t claw_im_catalog_list(claw_im_catalog_handle_t handle, const char *channel, size_t offset, size_t limit, cJSON **out);

/**
 * @brief Look up a session catalog entry by its public session ID
 *
 * @param[in]  handle  Catalog handle
 * @param[in]  id      Public session ID string
 * @param[out] out     Populated session metadata on success
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    id or out is NULL
 *       - ESP_ERR_INVALID_STATE  handle is NULL or catalog is uninitialized
 *       - ESP_ERR_NOT_FOUND      No entry matches id
 *       - ESP_ERR_NO_MEM         Out of memory flushing dirty catalog
 *       - Others                 Error from atomic file write while flushing dirty state
 */
esp_err_t claw_im_catalog_get(claw_im_catalog_handle_t handle, const char *id, claw_im_session_info_t *out);

/**
 * @brief Create a new persistent Web UI session and add it to the catalog
 *
 * @param[in]  handle  Catalog handle
 * @param[out] out     Populated metadata for the newly created session
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  out is NULL
 *       - Others               Error from agent_host_session_create() or claw_im_catalog_note()
 */
esp_err_t claw_im_catalog_create_session(claw_im_catalog_handle_t handle, claw_im_session_info_t *out);

/**
 * @brief Rename a session in the catalog
 *
 * @param[in] handle  Catalog handle
 * @param[in] id      Public session ID string
 * @param[in] title   New non-empty title (< CLAW_SESSION_TITLE_SIZE bytes)
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    id or title is NULL, empty, or too long
 *       - ESP_ERR_INVALID_STATE  handle is NULL or catalog is uninitialized
 *       - ESP_ERR_NOT_FOUND      No entry matches id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - Others                 Error from atomic file write
 */
esp_err_t claw_im_catalog_rename(claw_im_catalog_handle_t handle, const char *id, const char *title);

/**
 * @brief Delete a session from the Agent host and remove it from the catalog
 *
 * @param[in] handle  Catalog handle
 * @param[in] id      Public session ID string
 *
 * @return
 *       - ESP_OK          On success
 *       - ESP_ERR_NO_MEM  Out of memory
 *       - Others          Error from claw_im_catalog_get(), agent_host_session_delete(), or atomic file write
 */
esp_err_t claw_im_catalog_delete_session(claw_im_catalog_handle_t handle, const char *id);

/**
 * @brief Update the delivery state string for a cataloged session
 *
 *        Succeeds as a no-op if session_id is not present in the catalog.
 *
 * @param[in] handle      Catalog handle
 * @param[in] session_id  Numeric Agent session ID
 * @param[in] state       Delivery state label string
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or state is NULL, or catalog is uninitialized
 *       - ESP_ERR_NO_MEM       Out of memory
 *       - Others               Error from atomic file write
 */
esp_err_t claw_im_catalog_set_delivery(claw_im_catalog_handle_t handle, uint32_t session_id, const char *state);

/**
 * @brief Invoke the registered catalog change callback, if any
 *
 * @note Call without holding internal catalog locks; the callback may enqueue HTTP work.
 *
 * @param[in] handle  Catalog handle, NULL is ignored
 */
void claw_im_catalog_notify(claw_im_catalog_handle_t handle);

/**
 * @brief Register or clear the catalog change notification callback
 *
 * @param[in] handle    Catalog handle, NULL is ignored
 * @param[in] callback  Notification callback, or NULL to clear
 * @param[in] ctx       Borrowed user context passed to callback
 */
void claw_im_catalog_set_change_callback(claw_im_catalog_handle_t handle, void (*callback)(void *), void *ctx);

/**
 * @brief One Web delivery just stored beside a session transcript
 *
 *        session and text are borrowed and valid only for the duration of the notice callback.
 */
typedef struct {
    char session[CLAW_SESSION_PUBLIC_ID_SIZE]; /*!< Public session id that received the delivery */
    double id;                                 /*!< Id assigned in that session's delivery file */
    double after;                              /*!< Transcript length when the delivery was stored */
    const char *text;                          /*!< Delivery text */
} claw_im_catalog_notice_t;

/**
 * @brief Register or clear the callback invoked after a Web delivery is stored
 *
 *        Echoes of the newest assistant message do not invoke this callback.
 *        The callback runs without the catalog lock and may enqueue HTTP work.
 *
 * @param[in] handle    Catalog handle, NULL is ignored
 * @param[in] callback  Notice callback, or NULL to clear
 * @param[in] ctx       Borrowed user context passed to callback
 */
void claw_im_catalog_set_notice_callback(claw_im_catalog_handle_t handle,
                                         void (*callback)(const claw_im_catalog_notice_t *notice, void *ctx),
                                         void *ctx);

/**
 * @brief Open a session, record activity, and submit a Web message event
 *
 * @param[in] handle      Catalog handle
 * @param[in] info        Session metadata (must provide non-zero session_id, channel, and chat_id)
 * @param[in] text        Message text (up to CLAW_EVENT_MAX_TEXT_BYTES)
 * @param[in] message_id  Message and correlation identifier
 * @param[in] request_id  Prompt being answered, zero for a new message
 * @param[in] sender_id   Browser session identity, NULL for clients without approval support
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    Any required argument is NULL or info->session_id is 0
 *       - ESP_ERR_NOT_SUPPORTED  publish_input callback was not configured
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_INVALID_SIZE   channel, chat_id, message_id, or text is empty or exceeds event limits
 *       - Others                 Error from agent_host_session_open(), claw_im_catalog_note(), or publish_input
 */
esp_err_t claw_im_catalog_submit(claw_im_catalog_handle_t handle, const claw_im_session_info_t *info, const char *text, const char *message_id,
                                 const char *sender_id, uint32_t request_id);

/**
 * @brief Read paginated session history from the Agent runtime as JSON
 *
 *        Adds a `notices` array of Web deliveries stored beside the transcript.
 *        Each item is `{id, text, after}`, where `after` is the transcript length
 *        when that delivery was stored. The array is empty when the session has none.
 *
 * @note The caller owns *out and must free it with cJSON_Delete().
 *
 * @param[in]  handle      Catalog handle. NULL still returns transcript history with an empty `notices` array
 * @param[in]  session_id  Numeric Agent session ID
 * @param[in]  before      History cursor offset
 * @param[in]  limit       Maximum number of history entries to fetch
 * @param[out] out         Parsed cJSON history document on success, NULL on failure
 *
 * @return
 *       - ESP_OK                    On success
 *       - ESP_ERR_INVALID_ARG       out is NULL
 *       - ESP_ERR_NO_MEM            Out of memory
 *       - ESP_ERR_INVALID_SIZE      Serialized history exceeds the 1 MiB read buffer cap
 *       - ESP_ERR_INVALID_RESPONSE  Returned history text is not valid JSON
 *       - Others                    Error from claw_agent_session_read_history()
 */
esp_err_t claw_im_catalog_read_history(claw_im_catalog_handle_t handle, uint32_t session_id, size_t before, size_t limit, cJSON **out);

/**
 * @brief Store one Web-channel delivery beside the matching session transcript
 *
 *        Selects the catalog entry with source `web`, the same chat_id, and the
 *        greatest activity order. When the newest transcript message is already
 *        this assistant text, nothing is stored. Otherwise the text is appended
 *        to that session's delivery file. `after` is the transcript length at
 *        this call. A session keeps at most 32 deliveries and drops the oldest.
 *        A stored delivery runs the notice callback. An echo of the newest
 *        assistant message stores nothing and runs the catalog change callback.
 *
 * @param[in] handle   Catalog handle
 * @param[in] channel  Destination channel. Only "web" is accepted
 * @param[in] chat_id  Destination chat id. Required, non-empty
 * @param[in] text     Delivery text. Required, non-empty, at most 8192 bytes unless it
 *                     matches the newest assistant message
 *
 * @return
 *       - ESP_OK                  Stored, or recognized as the newest assistant message
 *       - ESP_ERR_INVALID_ARG     handle, channel, chat_id, or text is NULL, text or chat_id is empty,
 *                                 or channel is not "web"
 *       - ESP_ERR_INVALID_STATE   handle is uninitialized
 *       - ESP_ERR_NOT_FOUND       No Web session has this chat_id
 *       - ESP_ERR_INVALID_SIZE    text exceeds 8192 bytes
 *       - ESP_ERR_INVALID_RESPONSE Transcript history is missing a numeric total
 *       - ESP_ERR_NO_MEM          Out of memory
 *       - Others                  Error from claw_agent_session_read_history() or the delivery file write
 */
esp_err_t claw_im_catalog_deliver(claw_im_catalog_handle_t handle, const char *channel, const char *chat_id,
                                  const char *text);

#ifdef __cplusplus
}
#endif
