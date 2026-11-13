// Bounded copies for Console consumers. The native service remains the sole
// reader of Rust streams. Stop the event source and readers before delete.
#pragma once
#include "claw_agent_service.h"
typedef struct app_cli_mailbox_t *app_cli_mailbox_handle_t;
typedef struct {
    claw_agent_event_kind_t kind;
    uint32_t session_id, turn_id, request_id;
    claw_agent_turn_origin_t origin;
    char *text;
} app_cli_event_t;
esp_err_t app_cli_mailbox_create(app_cli_mailbox_handle_t *out);
void app_cli_mailbox_delete(app_cli_mailbox_handle_t handle);
esp_err_t app_cli_mailbox_track(app_cli_mailbox_handle_t handle, uint32_t id);
void app_cli_mailbox_forget(app_cli_mailbox_handle_t handle, uint32_t id);
bool app_cli_mailbox_owns(app_cli_mailbox_handle_t handle, uint32_t id);
// Discards the previous closed stream's copies before reopening it.
esp_err_t app_cli_mailbox_prepare_open(app_cli_mailbox_handle_t handle, uint32_t id);
// Call only after the native open returned an error; permits a later retry.
void app_cli_mailbox_open_failed(app_cli_mailbox_handle_t handle, uint32_t id);
// Returns false only for untracked sessions. Never prints or calls Agent APIs.
bool app_cli_mailbox_observe(app_cli_mailbox_handle_t handle, const claw_agent_service_event_t *view, esp_err_t *error);
esp_err_t app_cli_mailbox_receive(app_cli_mailbox_handle_t handle, uint32_t id, uint32_t timeout_ms,
                                  app_cli_event_t *out);
esp_err_t app_cli_mailbox_wait_closed(app_cli_mailbox_handle_t handle, uint32_t id, uint32_t timeout_ms);
void app_cli_event_free(app_cli_event_t *event);
