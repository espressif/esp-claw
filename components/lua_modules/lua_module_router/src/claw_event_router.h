/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Instance-owned event admission, ordered Lua actions and persistent rule management.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "claw_event.h"
#include "claw_execution_context.h"
#include "claw_lua_runtime.h"
#include "esp_err.h"

typedef struct claw_event_router_t *claw_event_router_handle_t;

// Fixed, application-injected native actions. ESP_OK transfers exactly one
// completion (possibly inline); rejection transfers nothing. Copy borrowed
// request strings before returning. The control/completion contexts remain
// valid until completion; never retain them afterwards. begin must not block.
// ESP_ERR_NOT_FINISHED means no work was accepted: the router retries this
// action cooperatively within its original deadline, without replaying earlier
// actions. Other rejection errors are terminal (subject to fail_open).
typedef struct {
    const claw_execution_context_t *execution;
    bool (*stop_requested)(void *ctx);
    void *stop_ctx;
    void (*complete)(esp_err_t result, void *ctx);
    void *complete_ctx;
} claw_event_router_action_context_t;
typedef struct {
    const char *channel, *chat_id, *message, *message_id, *event_type, *link_url, *link_label;
} claw_event_router_message_t;
typedef struct {
    uint32_t session_id, request_id; // Zero uses the trusted execution context.
    const char *text;
} claw_event_router_input_t;
typedef esp_err_t (*claw_event_router_im_send_fn)(void *ctx, const claw_event_router_message_t *message,
                                                  const claw_event_router_action_context_t *action);
typedef esp_err_t (*claw_event_router_agent_input_fn)(void *ctx, const claw_event_router_input_t *input,
                                                      const claw_event_router_action_context_t *action);
// Admission is synchronous. Payload and trusted native ingress context are borrowed.
#define CLAW_ROUTER_COMMAND_RECEIPTS 4
typedef char claw_router_command_id_t[17];
typedef esp_err_t (*claw_event_router_app_command_fn)(void *ctx, const claw_execution_context_t *ingress,
                                                      const char *rule, const char *app_id, const char *command, const char *payload_json, claw_router_command_id_t reply_id);

typedef enum {
    CLAW_EVENT_ROUTER_UNMATCHED,
    CLAW_EVENT_ROUTER_PROCESSED,
    CLAW_EVENT_ROUTER_CONSUMED,
    CLAW_EVENT_ROUTER_DROPPED,
} claw_event_router_route_t;

typedef struct {
    char event_id[48];
    claw_event_router_route_t route;
    uint32_t matched_rules;
    uint32_t action_count;
    uint32_t failed_actions;
    esp_err_t last_error;
    int64_t handled_at_ms;
    uint64_t revision; // Snapshot acquired when this event starts execution.
    char first_rule_id[64];
    char ack[256];
    uint8_t command_count;
    claw_router_command_id_t command_ids[CLAW_ROUTER_COMMAND_RECEIPTS];
} claw_event_router_result_t;

// Borrowed values; called on a separate bounded result worker without router locks.
// Callback envelopes remain charged to admission until return. Never stop or
// delete this router from its own callback. Publication/CRUD are reentrant.
typedef void (*claw_event_router_result_cb_t)(const claw_event_t *event, const claw_event_router_result_t *result,
                                              const claw_execution_context_t *execution, void *ctx);
typedef struct {
    claw_lua_runtime_handle_t runtime; // Borrowed; outlives this router and all its jobs.
    const char *rules_path;          // Required writable rules document.
    const char *recovery_rules_path; // Optional read-only seed; used ONLY when rules_path is missing.
    size_t max_rules;                // 1..128.
    size_t max_actions_per_rule;     // 1..16.
    size_t max_document_bytes;       // Up to 256 KiB.
    size_t max_rule_snapshots;       // Current + retained old versions, 2..32.
    size_t max_snapshot_bytes;       // Parsed/compiled snapshots, up to 32 MiB.
    size_t result_history_len;       // Bounded terminal receipts, 1..128.
    size_t event_queue_len;          // 1..64; excludes the current event.
    size_t max_active_events;        // 1..16. Set 1 for one active action; unaccepted retries may yield to other keys.
    size_t max_event_bytes;          // Queued/active/copying envelopes, up to 16 MiB.
    uint32_t script_timeout_ms;      // Up to 30000.
    uint32_t event_timeout_ms;       // Up to 120000; includes queueing/actions/relays.
    uint32_t task_stack_bytes;       // 8192..65536.
    claw_event_router_im_send_fn im_send; // Optional native actions; no registry or dispatch queue.
    claw_event_router_agent_input_fn agent_input;
    claw_event_router_app_command_fn app_command;
    void *action_ctx; // Borrowed until this router has drained.
    claw_event_router_result_cb_t on_result;
    void *user_ctx;
} claw_event_router_config_t;

// Recommended limits; callers still provide paths, runtime and callbacks explicitly.
#define CLAW_EVENT_ROUTER_DEFAULT_CONFIG()                                                                             \
    {                                                                                                                  \
        .max_rules = 32, .max_actions_per_rule = 8, .max_document_bytes = 128 * 1024, .max_rule_snapshots = 4,         \
        .max_snapshot_bytes = 4 * 1024 * 1024, .result_history_len = 32, .event_queue_len = 16,                        \
        .max_active_events = 4, .max_event_bytes = 256 * 1024, .script_timeout_ms = 5000, .event_timeout_ms = 10000,   \
        .task_stack_bytes = 16384,                                                                                     \
    }

esp_err_t claw_event_router_create(const claw_event_router_config_t *config, claw_event_router_handle_t *out);
esp_err_t claw_event_router_start(claw_event_router_handle_t handle);
// Terminal stop: reject new events, cancel active work, drain. Timeout retains
// the instance. Quiesce external callers before delete; no forced task deletion.
esp_err_t claw_event_router_stop(claw_event_router_handle_t handle, uint32_t wait_ms);
esp_err_t claw_event_router_delete(claw_event_router_handle_t handle);
// Copies the envelope and immutable HOST context. Never derive authority from
// event source/payload fields. Full queue rejects without accepting the event.
esp_err_t claw_event_router_publish(claw_event_router_handle_t handle, const claw_event_t *event,
                                    const claw_execution_context_t *context);
// Trusted native producers only: the host context is derived from the event envelope.
// NULL principal uses the generic native ingress identity.
esp_err_t claw_event_router_publish_native(claw_event_router_handle_t handle, const claw_event_t *event,
                                           const char *principal);
esp_err_t claw_event_router_publish_trigger(claw_event_router_handle_t handle, const char *source, const char *type,
                                            const char *key, const char *payload_json);
esp_err_t claw_event_router_cancel_event(claw_event_router_handle_t handle, const char *event_id,
                                         const claw_execution_context_t *context);
esp_err_t claw_event_router_purge_queue(claw_event_router_handle_t handle, const char *event_type, const char *source,
                                        const claw_execution_context_t *context, size_t *cancelled);

// Rules are immutable snapshots for an in-flight event; changes apply to later
// events. File updates are serialized, fsync/renamed, then swapped into memory.
// Unknown legacy fields/actions fail explicitly; corrupt data is never replaced
// by recovery defaults. JSON outputs are complete owned allocations.
esp_err_t claw_event_router_reload(claw_event_router_handle_t handle);
esp_err_t claw_event_router_list_rules_json(claw_event_router_handle_t handle, char **out_json);
esp_err_t claw_event_router_get_rule_json(claw_event_router_handle_t handle, const char *id, char **out_json);
// Read JSON and revision from the same snapshot. Revisions are instance-scoped;
// read again after reconnect/reboot. replace is compare-and-swap under edits lock.
esp_err_t claw_event_router_read_rules(claw_event_router_handle_t handle, char **out_json, uint64_t *revision);
esp_err_t claw_event_router_replace_rules_json(claw_event_router_handle_t handle, const char *json,
                                               uint64_t expected_revision, uint64_t *out_revision);
typedef struct {
    size_t queued, active, parked, admitted_count, admitted_bytes, snapshots, snapshot_bytes;
    uint64_t revision;
} claw_event_router_stats_t;
esp_err_t claw_event_router_get_stats(claw_event_router_handle_t handle, claw_event_router_stats_t *out);
esp_err_t claw_event_router_add_rule_json(claw_event_router_handle_t handle, const char *json);
esp_err_t claw_event_router_update_rule_json(claw_event_router_handle_t handle, const char *json);
esp_err_t claw_event_router_delete_rule(claw_event_router_handle_t handle, const char *id);
esp_err_t claw_event_router_get_last_result(claw_event_router_handle_t handle, claw_event_router_result_t *out);
// NOT_FINISHED while admitted; NOT_FOUND for an unknown/evicted/foreign ID.
// Restricted callers can query only their own host identity and parent Session.
esp_err_t claw_event_router_get_event_result(claw_event_router_handle_t handle, const char *event_id,
                                             const claw_execution_context_t *context, claw_event_router_result_t *out);
void claw_event_router_free_buffer(void *buffer);
