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

typedef enum {
    CLAW_EVENT_ROUTER_UNMATCHED,
    CLAW_EVENT_ROUTER_PROCESSED,
    CLAW_EVENT_ROUTER_CONSUMED,
    CLAW_EVENT_ROUTER_DROPPED,
} claw_event_router_route_t;

typedef struct {
    claw_event_router_route_t route;
    uint32_t matched_rules;
    uint32_t action_count;
    uint32_t failed_actions;
    esp_err_t last_error;
    int64_t handled_at_ms;
    char first_rule_id[64];
    char ack[256];
} claw_event_router_result_t;

// Borrowed values; called without router locks. Keep bounded and never stop or
// delete this router from its own callback. Publication/CRUD are reentrant.
typedef void (*claw_event_router_result_cb_t)(const claw_event_t *event, const claw_event_router_result_t *result,
                                              void *ctx);
typedef struct {
    claw_lua_runtime_handle_t runtime; // Borrowed; outlives this router and all its jobs.
    const char *rules_path;
    const char *recovery_rules_path; // Read only; used ONLY when rules_path is missing.
    size_t max_rules;                // Default 32, max 128.
    size_t max_actions_per_rule;     // Default 8, max 16.
    size_t max_document_bytes;       // Default 128 KiB, max 256 KiB.
    size_t event_queue_len;          // Default 16, max 64; excludes the current event.
    uint32_t script_timeout_ms;      // Default 5000, max 30000.
    uint32_t event_timeout_ms;       // Default 10000, max 120000; includes queueing/actions/relays.
    uint32_t task_stack_bytes;       // Default 16384, at least 8192.
    claw_event_router_result_cb_t on_result;
    void *user_ctx;
} claw_event_router_config_t;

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
esp_err_t claw_event_router_add_rule_json(claw_event_router_handle_t handle, const char *json);
esp_err_t claw_event_router_update_rule_json(claw_event_router_handle_t handle, const char *json);
esp_err_t claw_event_router_delete_rule(claw_event_router_handle_t handle, const char *id);
esp_err_t claw_event_router_get_last_result(claw_event_router_handle_t handle, claw_event_router_result_t *out);
void claw_event_router_free_buffer(void *buffer);
