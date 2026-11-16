/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "agent_host.h"
#include "claw_event.h"
#include "cJSON.h"

#define CLAW_SESSION_PUBLIC_ID_SIZE 33
#define CLAW_SESSION_TITLE_SIZE 97

typedef struct {
    char id[CLAW_SESSION_PUBLIC_ID_SIZE];
    uint32_t session_id;
    char channel[32];
    char chat_id[96];
    char alias[33];
    char title[CLAW_SESSION_TITLE_SIZE];
    char delivery_state[16];
    uint32_t agent_id;
    uint64_t activity;
} claw_im_session_info_t;

/* Transport metadata only. Rust owns session lifecycle and transcripts.
 * Calls serialize on the object mutex; destroy only after stopping all callers. */
typedef struct claw_im_catalog_t *claw_im_catalog_handle_t;
typedef esp_err_t (*claw_im_catalog_publish_fn)(const claw_event_t *event, void *ctx);
typedef struct {
    const char *path;
    agent_host_handle_t agent;
    claw_im_catalog_publish_fn publish_input; // Borrowed; same native ingress as platform IM.
    void *publish_ctx;
} claw_im_catalog_config_t;
esp_err_t claw_im_catalog_create(const claw_im_catalog_config_t *config, claw_im_catalog_handle_t *ret_handle);
// Failed dirty-state flush retains the object for retry; quiesce callers first.
esp_err_t claw_im_catalog_delete(claw_im_catalog_handle_t handle);
esp_err_t claw_im_catalog_note(claw_im_catalog_handle_t handle, uint32_t session_id, const char *channel, const char *chat_id, const char *text);
esp_err_t claw_im_catalog_list(claw_im_catalog_handle_t handle, const char *channel, size_t offset, size_t limit, cJSON **out);
esp_err_t claw_im_catalog_get(claw_im_catalog_handle_t handle, const char *id, claw_im_session_info_t *out);
esp_err_t claw_im_catalog_create_session(claw_im_catalog_handle_t handle, claw_im_session_info_t *out);
esp_err_t claw_im_catalog_rename(claw_im_catalog_handle_t handle, const char *id, const char *title);
esp_err_t claw_im_catalog_delete_session(claw_im_catalog_handle_t handle, const char *id);
esp_err_t claw_im_catalog_set_delivery(claw_im_catalog_handle_t handle, uint32_t session_id, const char *state);
void claw_im_catalog_notify(claw_im_catalog_handle_t handle);
void claw_im_catalog_set_change_callback(claw_im_catalog_handle_t handle, void (*callback)(void *), void *ctx);
esp_err_t claw_im_catalog_submit(claw_im_catalog_handle_t handle, const claw_im_session_info_t *info, const char *text, const char *message_id);
esp_err_t claw_im_catalog_read_history(claw_im_catalog_handle_t handle, uint32_t session_id, size_t before, size_t limit, cJSON **out);
