/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "claw_agent_service.h"
#include "claw_im_catalog.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t claw_im_session_set_agent_service(claw_agent_service_handle_t service);
claw_agent_service_handle_t claw_im_session_get_agent_service(void);

/* Application-owned catalog, bound before starting any IM ingress. */
esp_err_t claw_im_session_set_catalog(claw_im_catalog_handle_t catalog);
claw_im_catalog_handle_t claw_im_session_get_catalog(void);

typedef struct {
    uint32_t session_id;
    uint32_t request_id;
} claw_im_session_input_t;

/* IM ingress helper: resolve channel+chat to the global AgentSystem ids, wrap
 * ordinary Agent input as
 * <message channel="..." chat_id="...">...</message>, then publish it.
 * /session remains an unwrapped control message parsed by the IM command layer and
 * therefore does not create an implicit session. */
esp_err_t claw_im_session_publish_message(
    const char *source_cap,
    const char *channel,
    const char *chat_id,
    claw_agent_session_persistence_t persistence,
    const char *text,
    const char *sender_id,
    const char *message_id);

/* Resolve one inbound IM message before it is published to the event router.
 * A pending AgentSystem input request takes precedence; otherwise this returns
 * the chat's selected session, creating/opening one when needed. */
esp_err_t claw_im_session_prepare_input(
    const char *channel,
    const char *chat_id,
    claw_agent_session_persistence_t persistence,
    claw_im_session_input_t *out_input);

esp_err_t claw_im_session_get_selected(const char *channel,
                                       const char *chat_id,
                                       uint32_t *out_session_id);
esp_err_t claw_im_session_select(const char *channel,
                                 const char *chat_id,
                                 uint32_t session_id);

/* True only for sessions referenced by an IM chat cursor or pending IM input
 * request. This reflects IM bindings, not ownership of a Rust event stream. */
bool claw_im_session_is_managed(uint32_t session_id);

esp_err_t claw_im_session_mark_open(uint32_t session_id);
esp_err_t claw_im_session_mark_closed(uint32_t session_id);
esp_err_t claw_im_session_forget(uint32_t session_id);

esp_err_t claw_im_session_note_input_request(const char *channel,
                                             const char *chat_id,
                                             uint32_t session_id,
                                             uint32_t request_id);
esp_err_t claw_im_session_clear_input_request(uint32_t session_id,
                                              uint32_t request_id);
esp_err_t claw_im_session_clear_session_input(uint32_t session_id);

#ifdef __cplusplus
}
#endif
