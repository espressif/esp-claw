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

typedef struct router_rules_t {
    atomic_uint refs;
    cJSON *root;
} router_rules_t;

typedef struct router_event_t {
    claw_event_t event;
    claw_execution_context_t context;
    bool cancelled;
    unsigned hops;
    struct router_event_t *next;
} router_event_t;

struct claw_event_router_t {
    claw_event_router_config_t config;
    char *rules_path, *recovery_path;
    SemaphoreHandle_t mutex, edits, lifecycle, wake;
    bool started, stopping;
    atomic_bool running;
    router_rules_t *rules;
    router_event_t *head, *tail, *active;
    size_t queued;
    claw_lua_job_id_t active_job;
    claw_event_router_result_t last;
};

void router_lock(claw_event_router_handle_t h);
void router_unlock(claw_event_router_handle_t h);
router_rules_t *router_rules_acquire(claw_event_router_handle_t h);
void router_rules_release(router_rules_t *rules);
esp_err_t router_rules_load(claw_event_router_handle_t h, bool recover_missing);

// Strict objects reject duplicate/unknown fields, nested duplicate JSON keys,
// nonfinite numbers and old capability control fields before any side effects.
bool router_object_fields(const cJSON *object, const char *const *allowed);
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
