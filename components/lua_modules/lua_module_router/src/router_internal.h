/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Private router state: immutable rules snapshots, owned event queue and short state locks.
#pragma once
#include "claw_event_router.h"
#include "cJSON.h"
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#define ROUTER_ID_BYTES 64
#define ROUTER_FIELD_BYTES 96
#define ROUTER_PATH_BYTES 256
#define ROUTER_MAX_HOPS 8
#define ROUTER_POLL_MS 10
#define ROUTER_MAX_ARGS_BYTES (64 * 1024)
#define ROUTER_ERROR_FIELD_BYTES 128
#define ROUTER_ERROR_MESSAGE_BYTES 96
#define ROUTER_DESCRIPTION_MAX_BYTES 159

typedef enum { ROUTER_RESOURCE_NONE, ROUTER_RESOURCE_AGENT, ROUTER_RESOURCE_IM } router_resource_kind_t;

typedef struct router_plan_t router_plan_t;
typedef struct router_rules_t {
    atomic_uint refs;
    cJSON *root;
    router_plan_t *plans;
    claw_event_router_handle_t owner;
    size_t bytes;
    uint64_t revision;
} router_rules_t;

typedef struct router_execution_t router_execution_t;
typedef struct router_event_t {
    claw_event_t event;
    claw_execution_context_t context;
    bool cancelled, parked, native_ingress;
    router_execution_t *resume;
    claw_event_router_result_t result;
    size_t bytes;
    unsigned hops;
    struct router_event_t *next;
} router_event_t;

// One coordinator-owned execution. Completion callbacks only update the reserved
// result fields under the router lock; they never advance rules or free state.
struct router_execution_t {
    claw_event_router_handle_t owner;
    router_event_t *packet;
    claw_execution_context_t native_context;
    router_rules_t *rules;
    cJSON *context;
    const cJSON *next_rule, *rule, *action;
    const char *remainder;
    claw_event_router_result_t result;
    claw_lua_job_id_t job;
    bool waiting, completed, cancel_sent;
    bool native_action, retrying;
    int64_t retry_at_us;
    esp_err_t completion_error;
    uint64_t resource_ticket;
    uint64_t resource_session;
    router_resource_kind_t resource_kind;
    bool resource_claimed;
    char resource_channel[16], resource_chat[96];
};

typedef enum { ROUTER_EXEC_READY, ROUTER_EXEC_WAITING, ROUTER_EXEC_DONE } router_execution_state_t;

typedef struct {
    claw_event_router_result_t result;
    claw_execution_source_t source;
    uint64_t session_id;
    char principal[128];
} router_receipt_t;

struct claw_event_router_t {
    claw_event_router_config_t config;
    char *rules_path, *recovery_path;
    SemaphoreHandle_t mutex, edits, lifecycle, wake, result_wake;
    bool started, stopping;
    atomic_bool running, results_running;
    router_rules_t *rules;
    router_event_t *head, *tail, *result_head, *result_tail, *callback_packet;
    size_t queued, parked, admitted_count, admitted_bytes;
    size_t snapshot_count, snapshot_bytes;
    uint64_t revision, next_resource_ticket;
    router_execution_t *execution;
    claw_event_router_result_t last;
    router_receipt_t *receipts;
    size_t next_receipt;
};

void router_lock(claw_event_router_handle_t h);
void router_unlock(claw_event_router_handle_t h);
esp_err_t router_publish(claw_event_router_handle_t h, const claw_event_t *event,
                         const claw_execution_context_t *ctx, unsigned hops, bool native_ingress);
void router_execution_start(router_execution_t *execution);
router_execution_state_t router_execution_step(router_execution_t *execution);
void router_execution_reset(router_execution_t *execution);
TickType_t router_execution_wait_ticks(router_execution_t *execution);
router_rules_t *router_rules_acquire(claw_event_router_handle_t h);
void router_rules_release(router_rules_t *rules);
esp_err_t router_compile(router_rules_t *rules);
size_t router_plans_bytes(const router_plan_t *plans);
void router_plans_free(router_plan_t *plans);
// Direct scalar templates borrow literals/event fields. Only mixed templates
// allocate an exact-size string in owned; unsupported JSON paths use old renderer.
esp_err_t router_scalar(router_rules_t *rules, const cJSON *node, const claw_event_t *event,
                        const char **value, char **owned);
esp_err_t router_rules_load(claw_event_router_handle_t h, bool recover);

typedef enum { ROUTER_RULE_ADD, ROUTER_RULE_UPDATE, ROUTER_RULE_REMOVE } router_rule_edit_t;
// Optional diagnostic for a rejected rule edit.
typedef struct {
    char field[ROUTER_ERROR_FIELD_BYTES];     // Field path, empty when unavailable
    char message[ROUTER_ERROR_MESSAGE_BYTES]; // Diagnostic text, empty when unavailable
} router_rule_error_t;
// A non-NULL before_rule_id inserts a new rule at that rule's position instead of appending it.
esp_err_t router_edit_rule_json(claw_event_router_handle_t h, router_rule_edit_t edit, const char *input,
                                const char *before_rule_id, router_rule_error_t *detail);
bool router_json_valid(const cJSON *value);
const char *router_string(const cJSON *object, const char *key);
bool router_bool(const cJSON *object, const char *key, bool fallback);

bool router_rule_matches(const cJSON *rule, const claw_event_t *event, const char **remainder);
cJSON *router_event_context(const claw_event_t *event);
esp_err_t router_rule_context(cJSON *context, const cJSON *rule, const char *remainder);
// Render a copied tree. Whole-value placeholders preserve JSON types; missing
// references and outputs above the bounded action size fail, never become empty.
esp_err_t router_render(const cJSON *value, const cJSON *context, cJSON **out);
const char *router_event_key(const claw_event_t *event);
