/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Bounded copies for Console consumers. The native service remains the sole
// reader of Rust streams. Stop the event source and readers before delete.
#pragma once
#include "agent_host.h"
typedef struct agent_host_mailbox_t *agent_host_mailbox_handle_t;
typedef struct {
    claw_agent_event_kind_t kind;
    uint32_t session_id, turn_id, request_id;
    claw_agent_turn_origin_t origin;
    char *text;
} agent_host_mailbox_event_t;
esp_err_t agent_host_mailbox_create(agent_host_mailbox_handle_t *out);
void agent_host_mailbox_delete(agent_host_mailbox_handle_t handle);
esp_err_t agent_host_mailbox_track(agent_host_mailbox_handle_t handle, uint32_t id);
void agent_host_mailbox_forget(agent_host_mailbox_handle_t handle, uint32_t id);
bool agent_host_mailbox_owns(agent_host_mailbox_handle_t handle, uint32_t id);
// Discards the previous closed stream's copies before reopening it.
esp_err_t agent_host_mailbox_prepare_open(agent_host_mailbox_handle_t handle, uint32_t id);
// Call only after the native open returned an error; permits a later retry.
void agent_host_mailbox_open_failed(agent_host_mailbox_handle_t handle, uint32_t id);
// Returns false only for untracked sessions. Never prints or calls Agent APIs.
bool agent_host_mailbox_observe(agent_host_mailbox_handle_t handle, const agent_host_event_t *view, esp_err_t *error);
esp_err_t agent_host_mailbox_receive(agent_host_mailbox_handle_t handle, uint32_t id, uint32_t timeout_ms,
                                     agent_host_mailbox_event_t *out);
esp_err_t agent_host_mailbox_wait_closed(agent_host_mailbox_handle_t handle, uint32_t id, uint32_t timeout_ms);
void agent_host_mailbox_event_free(agent_host_mailbox_event_t *event);
