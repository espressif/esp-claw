/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "claw_event.h"
#include "claw_execution_context.h"
#include "claw_lua_runtime.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Instance-owned event router handle
 *
 *        Provides bounded event admission, ordered per-key Lua and native action execution,
 *        and persistent rule snapshot management.
 */
typedef struct claw_event_router_t *claw_event_router_handle_t;

/**
 * @brief Asynchronous control and completion context passed to injected native actions
 *
 *        Returning ESP_OK from a native action transfers responsibility for invoking complete()
 *        exactly once (possibly inline); returning any error transfers nothing. Borrowed request
 *        strings must be copied before returning. The control and completion contexts remain
 *        valid until complete() is called and must not be retained afterwards. Action begin
 *        callbacks must not block. Returning ESP_ERR_NOT_FINISHED indicates no work was accepted,
 *        causing the router to retry cooperatively within the original deadline without replaying
 *        earlier actions; other rejection errors are terminal (subject to fail_open).
 */
typedef struct {
    const claw_execution_context_t *execution;   /*!< Borrowed trusted execution context for the event */
    bool (*stop_requested)(void *ctx);           /*!< Poll callback returning true when event/router is cancelling */
    void *stop_ctx;                              /*!< Context pointer passed to stop_requested */
    void (*complete)(esp_err_t result, void *ctx); /*!< One-shot completion callback for an accepted action */
    void *complete_ctx;                          /*!< Context pointer passed to complete */
    const claw_event_t *native_event; /*!< Original native event borrowed only during the synchronous action callback; do not retain for async complete() */
} claw_event_router_action_context_t;

/**
 * @brief Borrowed IM message fields rendered for an `im_send` router action
 */
typedef struct {
    const char *channel, *chat_id, *message, *message_id, *event_type, *link_url, *link_label; /*!< Borrowed IM message fields */
} claw_event_router_message_t;

/**
 * @brief Borrowed Agent input payload rendered for an `agent_input` router action
 */
typedef struct {
    uint32_t session_id, request_id; /*!< Target session and request IDs; 0 uses the trusted execution context */
    const char *text;                /*!< Borrowed user/trigger input text */
} claw_event_router_input_t;

/**
 * @brief Application-injected callback implementing the `im_send` router action
 *
 *        Must not block. Returning ESP_OK transfers one completion via action->complete().
 *
 * @param[in] ctx      Borrowed action_ctx from router configuration
 * @param[in] message  Borrowed rendered message fields
 * @param[in] action   Control and completion callbacks
 *
 * @return
 *       - ESP_OK                Action accepted; caller will invoke action->complete() once
 *       - ESP_ERR_NOT_FINISHED  Not accepted now; router retries cooperatively within deadline
 *       - Others                Terminal rejection error
 */
typedef esp_err_t (*claw_event_router_im_send_fn)(void *ctx, const claw_event_router_message_t *message,
                                                  const claw_event_router_action_context_t *action);

/**
 * @brief Application-injected callback implementing the `agent_input` router action
 *
 *        Must not block. Returning ESP_OK transfers one completion via action->complete().
 *
 * @param[in] ctx     Borrowed action_ctx from router configuration
 * @param[in] input   Borrowed rendered Agent input
 * @param[in] action  Control and completion callbacks
 *
 * @return
 *       - ESP_OK                Action accepted; caller will invoke action->complete() once
 *       - ESP_ERR_NOT_FINISHED  Not accepted now; router retries cooperatively within deadline
 *       - Others                Terminal rejection error
 */
typedef esp_err_t (*claw_event_router_agent_input_fn)(void *ctx, const claw_event_router_input_t *input,
                                                      const claw_event_router_action_context_t *action);

/**
 * @brief Maximum number of app command receipts recorded per routed event result
 */
#define CLAW_ROUTER_COMMAND_RECEIPTS 4

/**
 * @brief Null-terminated app command receipt identifier (16 characters + NUL)
 */
typedef char claw_router_command_id_t[17];

/**
 * @brief Application-injected synchronous callback implementing the `app_command` router action
 *
 *        Admission is synchronous. Payload and trusted native ingress context are borrowed.
 *
 * @param[in]  ctx           Borrowed action_ctx from router configuration
 * @param[in]  ingress       Borrowed trusted execution context
 * @param[in]  rule          ID of the matching router rule
 * @param[in]  app_id        Target app identifier
 * @param[in]  command       Command name
 * @param[in]  payload_json  Optional JSON payload string
 * @param[out] reply_id      Optional receipt buffer populated when a reply command ID is issued
 *
 * @return
 *       - ESP_OK  Command admitted
 *       - Others  Admission error
 */
typedef esp_err_t (*claw_event_router_app_command_fn)(void *ctx, const claw_execution_context_t *ingress,
                                                      const char *rule, const char *app_id, const char *command, const char *payload_json, claw_router_command_id_t reply_id);

/**
 * @brief Routing outcome for a completed event
 */
typedef enum {
    CLAW_EVENT_ROUTER_UNMATCHED, /*!< No enabled rule matched the event */
    CLAW_EVENT_ROUTER_PROCESSED, /*!< One or more rules matched without consuming or dropping */
    CLAW_EVENT_ROUTER_CONSUMED,  /*!< A matching rule with consume_on_match stopped further evaluation */
    CLAW_EVENT_ROUTER_DROPPED,   /*!< A matching rule executed a `drop` action */
} claw_event_router_route_t;

/**
 * @brief Terminal execution receipt for a routed event
 */
typedef struct {
    char event_id[48];                                            /*!< Event identifier */
    claw_event_router_route_t route;                              /*!< Final routing disposition */
    uint32_t matched_rules;                                       /*!< Number of rules that matched */
    uint32_t action_count;                                        /*!< Total actions attempted */
    uint32_t failed_actions;                                      /*!< Number of failed actions */
    esp_err_t last_error;                                         /*!< Last error encountered, or ESP_OK */
    int64_t handled_at_ms;                                        /*!< Completion wall-clock timestamp in ms */
    uint64_t revision;                                            /*!< Rule snapshot revision acquired at event start */
    char first_rule_id[64];                                       /*!< ID of the first matching rule, or empty */
    char ack[256];                                                /*!< Rendered ack string from the matching rule */
    uint8_t command_count;                                        /*!< Number of populated entries in command_ids */
    claw_router_command_id_t command_ids[CLAW_ROUTER_COMMAND_RECEIPTS]; /*!< Receipt IDs from `app_command` actions */
} claw_event_router_result_t;

/**
 * @brief Result notification callback invoked on a dedicated bounded result worker
 *
 *        All pointer arguments are borrowed and valid only for the duration of the callback.
 *        Called without router locks; envelopes remain charged to admission until return.
 *        Publication and rule CRUD APIs are reentrant from this callback.
 *
 * @note Never call claw_event_router_stop() or claw_event_router_delete() on this router from its own callback.
 *
 * @param[in] event      Borrowed completed event envelope
 * @param[in] result     Borrowed routing result receipt
 * @param[in] execution  Borrowed trusted execution context
 * @param[in] ctx        User context from router configuration
 */
typedef void (*claw_event_router_result_cb_t)(const claw_event_t *event, const claw_event_router_result_t *result,
                                              const claw_execution_context_t *execution, void *ctx);

/**
 * @brief Event router configuration
 */
typedef struct {
    claw_lua_runtime_handle_t runtime;            /*!< Borrowed Lua runtime; must outlive router and all its jobs */
    const char *rules_path;                       /*!< Required writable path to the rules JSON document */
    const char *recovery_rules_path;              /*!< Optional read-only seed; used at create when rules_path is missing or unusable */
    size_t max_rules;                             /*!< Maximum number of rules (1..128) */
    size_t max_actions_per_rule;                  /*!< Maximum actions per rule (1..16) */
    size_t max_document_bytes;                    /*!< Maximum rules JSON document size (up to 256 KiB) */
    size_t max_rule_snapshots;                    /*!< Current plus retained rule snapshots (2..32) */
    size_t max_snapshot_bytes;                    /*!< Memory cap for parsed/compiled snapshots (up to 32 MiB) */
    size_t result_history_len;                    /*!< Bounded terminal result receipt history (1..128) */
    size_t event_queue_len;                       /*!< Queued event limit excluding active events (1..64) */
    size_t max_active_events;                     /*!< Concurrent active events (1..16); set 1 for one active action;
                                                       unaccepted retries may yield to other keys */
    size_t max_event_bytes;                       /*!< Memory cap for queued/active/copying envelopes (up to 16 MiB) */
    uint32_t script_timeout_ms;                   /*!< Default timeout for `run_script` actions (1..30000 ms) */
    uint32_t event_timeout_ms;                    /*!< Overall event deadline including queueing/actions/relays (1..120000 ms) */
    uint32_t task_stack_bytes;                    /*!< Worker task stack size in bytes (8192..65536) */
    claw_event_router_im_send_fn im_send;         /*!< Optional `im_send` action callback; no registry or dispatch queue */
    claw_event_router_agent_input_fn agent_input; /*!< Optional `agent_input` action callback */
    claw_event_router_app_command_fn app_command; /*!< Optional `app_command` action callback */
    void *action_ctx;                             /*!< Context passed to native actions; borrowed until router has drained */
    claw_event_router_result_cb_t on_result;      /*!< Optional terminal result notification callback */
    void *user_ctx;                               /*!< User context passed to on_result */
} claw_event_router_config_t;

/**
 * @brief Recommended default limits for claw_event_router_config_t
 *
 *        Callers must still set runtime, rules_path, optional recovery_rules_path, and callbacks explicitly.
 */
#define CLAW_EVENT_ROUTER_DEFAULT_CONFIG()                                                                             \
    {                                                                                                                  \
        .max_rules = 32, .max_actions_per_rule = 8, .max_document_bytes = 128 * 1024, .max_rule_snapshots = 4,         \
        .max_snapshot_bytes = 4 * 1024 * 1024, .result_history_len = 32, .event_queue_len = 16,                        \
        .max_active_events = 4, .max_event_bytes = 256 * 1024, .script_timeout_ms = 5000, .event_timeout_ms = 10000,   \
        .task_stack_bytes = 16384,                                                                                     \
    }

/**
 * @brief Create an event router instance and load its initial rules snapshot
 *
 *        An unusable rules file is moved to `<rules_path>.corrupt` and replaced by the recovery
 *        rules, so a damaged file cannot block startup.
 *
 * @param[in]  config  Router configuration; paths are copied, runtime and callbacks are borrowed
 * @param[out] out     Created router handle, NULL on failure
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   config, out, runtime, rules_path, limits, or rules JSON is invalid
 *       - ESP_ERR_INVALID_SIZE  Rules document exceeds max_document_bytes
 *       - ESP_ERR_NOT_FOUND     Rules file (and recovery seed, if configured) not found
 *       - ESP_ERR_NO_MEM        Out of memory or snapshot budget exceeded
 *       - ESP_FAIL              Filesystem I/O error reading or persisting initial rules
 */
esp_err_t claw_event_router_create(const claw_event_router_config_t *config, claw_event_router_handle_t *out);

/**
 * @brief Start the router worker and result worker tasks
 *
 *        Idempotent if already started. Cannot restart after claw_event_router_stop().
 *
 * @param[in] handle  Event router handle
 *
 * @return
 *       - ESP_OK                 On success, or already started
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Router has already been stopped
 *       - ESP_ERR_NO_MEM         Failed to create worker or result worker task
 */
esp_err_t claw_event_router_start(claw_event_router_handle_t handle);

/**
 * @brief Perform terminal stop: reject new events, cancel active work, and drain workers
 *
 *        On timeout the instance remains live and must not be deleted. No forced task deletion
 *        is performed; retry stop or wait until drained.
 *
 * @note Must not be called from this router's own on_result callback. Quiesce external callers
 *       before calling claw_event_router_delete().
 *
 * @param[in] handle   Event router handle
 * @param[in] wait_ms  Maximum time to wait for edits and workers to drain, in milliseconds
 *
 * @return
 *       - ESP_OK                 Workers and pending edits drained
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from this router's own on_result callback
 *       - ESP_ERR_TIMEOUT        Edits or workers did not finish within wait_ms
 */
esp_err_t claw_event_router_stop(claw_event_router_handle_t handle, uint32_t wait_ms);

/**
 * @brief Delete a stopped, drained event router instance
 *
 * @note Quiesce external callers before calling delete.
 *
 * @param[in] handle  Event router handle, NULL is ignored
 *
 * @return
 *       - ESP_OK                 On success, or handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from own callback, still started/running, or rule edit in progress
 */
esp_err_t claw_event_router_delete(claw_event_router_handle_t handle);

/**
 * @brief Publish an event with an explicit trusted execution context
 *
 *        Copies the event envelope and immutable host context. Never derives authority from
 *        event source or payload fields. A full queue or byte budget rejects without accepting.
 *
 * @param[in] handle   Event router handle
 * @param[in] event    Event envelope to copy; must have non-empty source and event_type
 * @param[in] context  Trusted execution context
 *
 * @return
 *       - ESP_OK                 Event admitted to the router queue
 *       - ESP_ERR_INVALID_ARG    handle, event, context, UTF-8 strings, or payload_json is invalid
 *       - ESP_ERR_INVALID_SIZE   Event/context fields exceed size limits or hop limit exceeded
 *       - ESP_ERR_INVALID_STATE  Router is not started/stopping, or duplicate active/recent event_id
 *       - ESP_ERR_TIMEOUT        context->deadline_us has already expired
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - CLAW_LUA_ERR_BUSY      Event queue or admitted byte budget is full
 */
esp_err_t claw_event_router_publish(claw_event_router_handle_t handle, const claw_event_t *event,
                                    const claw_execution_context_t *context);

/**
 * @brief Publish an event from a trusted native producer
 *
 *        Derives a CLAW_EXECUTION_ROUTER host context from the event envelope.
 *
 * @param[in] handle     Event router handle
 * @param[in] event      Event envelope to copy
 * @param[in] principal  Optional principal identity; NULL uses the generic native ingress identity
 *
 * @return
 *       - ESP_OK                 Event admitted to the router queue
 *       - ESP_ERR_INVALID_ARG    handle, event, principal, or payload_json is invalid
 *       - ESP_ERR_INVALID_SIZE   Event fields exceed size limits
 *       - ESP_ERR_INVALID_STATE  Router is not started/stopping, or duplicate active/recent event_id
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - CLAW_LUA_ERR_BUSY      Event queue or admitted byte budget is full
 */
esp_err_t claw_event_router_publish_native(claw_event_router_handle_t handle, const claw_event_t *event,
                                           const char *principal);

/**
 * @brief Construct and publish a native trigger event
 *
 * @param[in] handle        Event router handle
 * @param[in] source        Non-empty producer source name
 * @param[in] type          Non-empty event type
 * @param[in] key           Non-empty trigger key stored in event.message_id
 * @param[in] payload_json  Optional JSON payload string
 *
 * @return
 *       - ESP_OK                 Event admitted to the router queue
 *       - ESP_ERR_INVALID_ARG    handle, source, type, key, or payload_json is NULL/invalid or too long
 *       - ESP_ERR_INVALID_SIZE   payload_json exceeds CLAW_EVENT_MAX_PAYLOAD_BYTES
 *       - ESP_ERR_INVALID_STATE  Router is not started/stopping
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - CLAW_LUA_ERR_BUSY      Event queue or admitted byte budget is full
 */
esp_err_t claw_event_router_publish_trigger(claw_event_router_handle_t handle, const char *source, const char *type,
                                            const char *key, const char *payload_json);

/**
 * @brief Request cancellation of a queued or active event visible to context
 *
 * @param[in] handle    Event router handle
 * @param[in] event_id  Non-empty event ID
 * @param[in] context   Caller execution context for ownership scoping
 *
 * @return
 *       - ESP_OK               Event found and marked cancelled
 *       - ESP_ERR_INVALID_ARG  handle, event_id (or empty), or context is NULL or invalid
 *       - ESP_ERR_NOT_FOUND    No matching queued or active event visible to context
 */
esp_err_t claw_event_router_cancel_event(claw_event_router_handle_t handle, const char *event_id,
                                         const claw_execution_context_t *context);

/**
 * @brief Cancel queued events matching optional type and source filters within context scope
 *
 * @param[in]  handle      Event router handle
 * @param[in]  event_type  Optional event type filter; NULL or empty matches all types
 * @param[in]  source      Optional source filter; NULL or empty matches all sources
 * @param[in]  context     Caller execution context for ownership scoping
 * @param[out] cancelled   Number of queued events marked cancelled
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle, context, or cancelled is NULL or invalid
 */
esp_err_t claw_event_router_purge_queue(claw_event_router_handle_t handle, const char *event_type, const char *source,
                                        const claw_execution_context_t *context, size_t *cancelled);

/**
 * @brief Reload rules from rules_path into a new immutable snapshot
 *
 *        In-flight events continue using the snapshot acquired when they started; reloaded rules
 *        apply to later events. Corrupt data is never replaced by recovery defaults.
 *
 * @param[in] handle  Event router handle
 *
 * @return
 *       - ESP_OK                 New rules snapshot installed
 *       - ESP_ERR_INVALID_ARG    handle is NULL or rules document fails validation
 *       - ESP_ERR_INVALID_SIZE   Rules file exceeds max_document_bytes
 *       - ESP_ERR_INVALID_STATE  Router is stopping or revision counter exhausted
 *       - ESP_ERR_NOT_FOUND      Rules file (and `.bak`) not found
 *       - ESP_ERR_NO_MEM         Out of memory or snapshot count/byte budget exceeded
 *       - ESP_FAIL               Filesystem I/O error
 */
esp_err_t claw_event_router_reload(claw_event_router_handle_t handle);

/**
 * @brief Serialize the current rules snapshot as a JSON array
 *
 *        Caller owns *out_json and must free it with claw_event_router_free_buffer().
 *
 * @param[in]  handle    Event router handle
 * @param[out] out_json  Allocated JSON string, NULL on failure
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or out_json is NULL
 *       - ESP_ERR_INVALID_STATE  No rules snapshot loaded
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_event_router_list_rules_json(claw_event_router_handle_t handle, char **out_json);

/**
 * @brief Serialize a single rule by ID from the current rules snapshot as JSON
 *
 *        Caller owns *out_json and must free it with claw_event_router_free_buffer().
 *
 * @param[in]  handle    Event router handle
 * @param[in]  id        Non-empty rule ID
 * @param[out] out_json  Allocated JSON string, NULL on failure
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, id (or empty), or out_json is NULL
 *       - ESP_ERR_INVALID_STATE  No rules snapshot loaded
 *       - ESP_ERR_NOT_FOUND      No rule with matching ID
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_event_router_get_rule_json(claw_event_router_handle_t handle, const char *id, char **out_json);

/**
 * @brief Read the rules JSON array and its revision from the same atomic snapshot
 *
 *        Revisions are instance-scoped; callers should re-read after reconnect or reboot.
 *        Caller owns *out_json and must free it with claw_event_router_free_buffer().
 *
 * @param[in]  handle    Event router handle
 * @param[out] out_json  Allocated JSON string, NULL on failure
 * @param[out] revision  Snapshot revision number
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle, out_json, or revision is NULL
 *       - ESP_ERR_INVALID_STATE  No rules snapshot loaded
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_event_router_read_rules(claw_event_router_handle_t handle, char **out_json, uint64_t *revision);

/**
 * @brief Atomically replace all rules using compare-and-swap on revision
 *
 *        Serialized under the edits lock, fsync/renamed to rules_path, then swapped into memory.
 *        Unknown fields/actions fail explicitly.
 *
 * @param[in]  handle             Event router handle
 * @param[in]  json               Complete JSON array of validated rules
 * @param[in]  expected_revision  Non-zero revision previously returned by claw_event_router_read_rules()
 * @param[out] out_revision       New snapshot revision on success
 *
 * @return
 *       - ESP_OK                 Rules persisted and swapped into memory
 *       - ESP_ERR_INVALID_ARG    handle, json, or out_revision is NULL, expected_revision is 0, or rules are invalid
 *       - ESP_ERR_INVALID_SIZE   Serialized rules exceed max_document_bytes
 *       - ESP_ERR_INVALID_STATE  Router is stopping, revision mismatch, or revision counter exhausted
 *       - ESP_ERR_NO_MEM         Out of memory or snapshot budget exceeded
 *       - ESP_FAIL               Filesystem I/O error persisting rules
 */
esp_err_t claw_event_router_replace_rules_json(claw_event_router_handle_t handle, const char *json,
                                               uint64_t expected_revision, uint64_t *out_revision);

/**
 * @brief Runtime queue, admission, and snapshot counters for an event router
 */
typedef struct {
    size_t queued, active, parked, admitted_count, admitted_bytes, snapshots, snapshot_bytes; /*!< Current queue, admission, and snapshot metrics */
    uint64_t revision;                                                                        /*!< Active rules snapshot revision */
} claw_event_router_stats_t;

/**
 * @brief Read a point-in-time snapshot of router statistics
 *
 * @param[in]  handle  Event router handle
 * @param[out] out     Destination statistics struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 */
esp_err_t claw_event_router_get_stats(claw_event_router_handle_t handle, claw_event_router_stats_t *out);

/**
 * @brief Add one rule from JSON, persist to disk, and install a new snapshot
 *
 *        File updates are serialized, fsync/renamed, then swapped into memory.
 *
 * @param[in] handle  Event router handle
 * @param[in] json    JSON object describing the new rule
 *
 * @return
 *       - ESP_OK                 Rule added and persisted
 *       - ESP_ERR_INVALID_ARG    handle or json is NULL/empty or rule JSON is invalid
 *       - ESP_ERR_INVALID_SIZE   Adding the rule exceeds max_rules or max_document_bytes
 *       - ESP_ERR_INVALID_STATE  Router is stopping, rule ID already exists, or revision counter exhausted
 *       - ESP_ERR_NO_MEM         Out of memory or snapshot budget exceeded
 *       - ESP_FAIL               Filesystem I/O error persisting rules
 */
esp_err_t claw_event_router_add_rule_json(claw_event_router_handle_t handle, const char *json);

/**
 * @brief Update an existing rule from JSON, persist to disk, and install a new snapshot
 *
 * @param[in] handle  Event router handle
 * @param[in] json    JSON object describing the replacement rule (matched by `id`)
 *
 * @return
 *       - ESP_OK                 Rule updated and persisted
 *       - ESP_ERR_INVALID_ARG    handle or json is NULL/empty or rule JSON is invalid
 *       - ESP_ERR_INVALID_SIZE   Updated rules exceed max_document_bytes
 *       - ESP_ERR_INVALID_STATE  Router is stopping or revision counter exhausted
 *       - ESP_ERR_NOT_FOUND      No existing rule matches the rule ID
 *       - ESP_ERR_NO_MEM         Out of memory or snapshot budget exceeded
 *       - ESP_FAIL               Filesystem I/O error persisting rules
 */
esp_err_t claw_event_router_update_rule_json(claw_event_router_handle_t handle, const char *json);

/**
 * @brief Delete a rule by ID, persist to disk, and install a new snapshot
 *
 * @param[in] handle  Event router handle
 * @param[in] id      Non-empty rule ID to delete
 *
 * @return
 *       - ESP_OK                 Rule deleted and persisted
 *       - ESP_ERR_INVALID_ARG    handle or id is NULL or empty
 *       - ESP_ERR_INVALID_STATE  Router is stopping or revision counter exhausted
 *       - ESP_ERR_NOT_FOUND      No rule matches id
 *       - ESP_ERR_NO_MEM         Out of memory or snapshot budget exceeded
 *       - ESP_FAIL               Filesystem I/O error persisting rules
 */
esp_err_t claw_event_router_delete_rule(claw_event_router_handle_t handle, const char *id);

/**
 * @brief Copy the most recent terminal routing result
 *
 * @param[in]  handle  Event router handle
 * @param[out] out     Destination result struct
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 */
esp_err_t claw_event_router_get_last_result(claw_event_router_handle_t handle, claw_event_router_result_t *out);

/**
 * @brief Look up the routing receipt for a specific event ID
 *
 *        Restricted callers (MODEL/MCP) can query only events matching their own source,
 *        principal, and parent session.
 *
 * @param[in]  handle    Event router handle
 * @param[in]  event_id  Non-empty event ID
 * @param[in]  context   Caller execution context for ownership scoping
 * @param[out] out       Destination result struct populated on ESP_OK
 *
 * @return
 *       - ESP_OK                Terminal receipt found and copied to out
 *       - ESP_ERR_INVALID_ARG   handle, event_id (or empty), context, or out is NULL or invalid
 *       - ESP_ERR_NOT_FINISHED  Event is still queued or active
 *       - ESP_ERR_NOT_FOUND     Event ID is unknown, evicted from history, or outside caller scope
 */
esp_err_t claw_event_router_get_event_result(claw_event_router_handle_t handle, const char *event_id,
                                             const claw_execution_context_t *context, claw_event_router_result_t *out);

/**
 * @brief Free a JSON buffer allocated by event router query APIs
 *
 * @param[in] buffer  Allocated buffer pointer, NULL is ignored
 */
void claw_event_router_free_buffer(void *buffer);

#ifdef __cplusplus
}
#endif
