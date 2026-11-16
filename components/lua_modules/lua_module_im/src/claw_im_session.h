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

typedef struct claw_im_session_t *claw_im_session_handle_t;
typedef esp_err_t (*claw_im_session_publish_fn)(const claw_event_t *event, void *user_ctx);
typedef struct {
    agent_host_handle_t agent;
    claw_im_catalog_handle_t catalog; // Borrowed; optional for ingress-only users.
    const char *bindings_namespace;   // Unique NVS namespace owned by this instance (1..15 bytes).
    claw_im_session_publish_fn publish;
    void *publish_ctx;
} claw_im_session_config_t;
esp_err_t claw_im_session_create(const claw_im_session_config_t *config, claw_im_session_handle_t *out);
// Quiesce ingress and Agent callbacks first. A failed dirty-state flush retains the handle.
esp_err_t claw_im_session_delete(claw_im_session_handle_t handle);

typedef struct {
    uint32_t session_id;
    uint32_t request_id;
} claw_im_session_input_t;

/* IM ingress helper: resolve channel+chat to the global AgentSystem ids, wrap
 * ordinary Agent input as
 * <message channel="..." chat_id="...">...</message>, then publish it.
 * /session remains an unwrapped control message parsed by the IM command layer and
 * therefore does not create an implicit session. */
esp_err_t claw_im_session_publish_message(claw_im_session_handle_t h, const char *source, const char *channel,
                                          const char *chat_id, claw_agent_session_persistence_t persistence,
                                          const char *text, const char *sender_id, const char *message_id);

/* Resolve one inbound IM message before it is published to the event router.
 * A pending AgentSystem input request takes precedence; otherwise this returns
 * the chat's selected session, creating/opening one when needed. */
esp_err_t claw_im_session_prepare_input(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                        claw_agent_session_persistence_t persistence,
                                        claw_im_session_input_t *out_input);

esp_err_t claw_im_session_get_selected(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                       uint32_t *out_session_id);
// Trusted host operation: opens the session before changing the binding.
esp_err_t claw_im_session_select(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                 uint32_t session_id);

esp_err_t claw_im_session_mark_closed(claw_im_session_handle_t h, uint32_t session_id);
esp_err_t claw_im_session_forget(claw_im_session_handle_t h, uint32_t session_id);

esp_err_t claw_im_session_note_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                             uint32_t session_id, uint32_t request_id);
// Resolve a pending request for an explicitly selected Session without changing
// the chat cursor; no match returns ESP_OK with request_id = 0.
esp_err_t claw_im_session_get_input_request(claw_im_session_handle_t h, const char *channel, const char *chat_id,
                                            uint32_t session_id, uint32_t *request_id);
esp_err_t claw_im_session_clear_input_request(claw_im_session_handle_t h, uint32_t session_id, uint32_t request_id);
esp_err_t claw_im_session_clear_session_input(claw_im_session_handle_t h, uint32_t session_id);

#ifdef __cplusplus
}
#endif
