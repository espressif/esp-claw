/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "router_internal.h"
#include "claw_event_router_console.h"
#include "esp_console.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "lua_module_router.h"
#include "lua_module_event_publisher.h"
#include "lauxlib.h"
#include "esp_timer.h"
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static atomic_bool gate_entered, gate_release;
static atomic_uint observed, callbacks;
static atomic_int fail_rename;
static atomic_bool hold_rename, rename_entered, release_rename;
static atomic_uint native_calls;
static const char *mount_root;
static claw_event_router_handle_t router;
static pthread_mutex_t result_lock = PTHREAD_MUTEX_INITIALIZER;
static claw_event_router_result_t latest;
static claw_execution_source_t seen_source;
static uint64_t seen_session;
static char seen_principal[128];
static char last_value[100];
static claw_event_router_action_context_t blocked_action;
static atomic_uint lane_blocked, lane_other, lane_same;
static uint64_t blocked_revision, other_revision;
static esp_err_t lane_send(void *ctx, const claw_event_router_message_t *message,
                           const claw_event_router_action_context_t *action)
{
    (void)ctx;
    router_execution_t *execution = action->complete_ctx;
    assert(execution->context == NULL); // Compiled native/ack path did not construct event JSON.
    if (!strcmp(message->message, "blocked")) {
        blocked_action = *action;
        blocked_revision = execution->result.revision;
        atomic_fetch_add(&lane_blocked, 1);
        return ESP_OK;
    }
    if (!strcmp(message->message, "other")) {
        other_revision = execution->result.revision;
        atomic_fetch_add(&lane_other, 1);
    } else {
        assert(!strcmp(message->message, "same"));
        atomic_fetch_add(&lane_same, 1);
    }
    action->complete(ESP_OK, action->complete_ctx);
    return ESP_OK;
}

static esp_err_t native_send(void *ctx, const claw_event_router_message_t *message,
                             const claw_event_router_action_context_t *action)
{
    (void)ctx;
    assert(action->execution->source == CLAW_EXECUTION_ROUTER);
    assert(action->execution->session_id == 42);
    assert(!action->stop_requested(action->stop_ctx));
    atomic_fetch_add(&native_calls, 1);
    if (!strcmp(message->message, "reject")) {
        return ESP_FAIL;    // Rejected begin must not wait for a callback.
    }
    assert(!strcmp(message->message, " /session new"));
    action->complete(ESP_OK, action->complete_ctx); // Completion before begin returns.
    return ESP_OK;
}

int __real_rename(const char *, const char *);
int __real_mkdir(const char *, mode_t);
int __wrap_mkdir(const char *path, mode_t mode)
{
    if (mount_root && !strcmp(path, mount_root)) {
        errno = EINVAL; // Match ESP-IDF FATFS at the mounted root.
        return -1;
    }
    return __real_mkdir(path, mode);
}

int __wrap_rename(const char *from, const char *to)
{
    if (atomic_load(&hold_rename)) {
        atomic_store(&rename_entered, true);
        while (!atomic_load(&release_rename)) {
            usleep(1000);
        }
    }
    int fail = atomic_load(&fail_rename);
    if (fail > 0 && atomic_fetch_sub(&fail_rename, 1) == 1) {
        errno = EIO;
        return -1;
    }
    if (access(to, F_OK) == 0) {
        errno = EEXIST; // Match ESP-IDF FATFS, which never replaces an existing destination.
        return -1;
    }
    return __real_rename(from, to);
}

static int gate(lua_State *L)
{
    (void)L;
    atomic_store(&gate_entered, true);
    while (!atomic_load(&gate_release)) {
        usleep(1000);
    }
    return 0;
}

static int record(lua_State *L)
{
    const claw_execution_context_t *context = claw_lua_runtime_context(L);
    pthread_mutex_lock(&result_lock);
    seen_source = context->source;
    seen_session = context->session_id;
    snprintf(seen_principal, sizeof(seen_principal), "%s", context->principal);
    snprintf(last_value, sizeof(last_value), "%s", luaL_checkstring(L, 1));
    pthread_mutex_unlock(&result_lock);
    atomic_fetch_add(&observed, 1);
    return 0;
}

static int probe_open(lua_State *L)
{
    static const luaL_Reg f[] = {{"gate", gate}, {"record", record}, {NULL, NULL}};
    luaL_newlib(L, f);
    return 1;
}

static void on_result(const claw_event_t *event, const claw_event_router_result_t *result, const claw_execution_context_t *execution, void *ctx)
{
    (void)execution;
    (void)event;
    (void)ctx;
    char *text = NULL;
    assert(claw_event_router_list_rules_json(router, &text) == ESP_OK);
    free(text);
    assert(claw_event_router_stop(router, 0) == ESP_ERR_INVALID_STATE);
    pthread_mutex_lock(&result_lock);
    latest = *result;
    pthread_mutex_unlock(&result_lock);
    atomic_fetch_add(&callbacks, 1);
}

static void file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    assert(f);
    assert(fwrite(text, 1, strlen(text), f) == strlen(text));
    assert(!fclose(f));
}

static void wait_count(atomic_uint *counter, unsigned n)
{
    int64_t deadline = esp_timer_get_time() + 5000000;
    while (atomic_load(counter) < n && esp_timer_get_time() < deadline) {
        usleep(1000);
    }
    assert(atomic_load(counter) >= n);
}

static void await_gate(void)
{
    int64_t deadline = esp_timer_get_time() + 3000000;
    while (!atomic_load(&gate_entered) && esp_timer_get_time() < deadline) {
        usleep(1000);
    }
    assert(atomic_load(&gate_entered));
}

static void event(claw_event_t *e, const char *id)
{
    memset(e, 0, sizeof(*e));
    strcpy(e->event_id, id);
    strcpy(e->source, "sensor");
    strcpy(e->event_type, "sample");
    e->text = " /session new";
    e->payload_json = "{\"number\":7,\"flag\":true,\"items\":[null,\"雪\"]}";
    e->session_id = UINT32_MAX;
}

static char *rule(const char *path, bool with_gate, const char *value)
{
    char *json = NULL;
    assert(asprintf(&json,
                    "{\"id\":\"test\",\"match\":{\"event_type\":\"sample\"},\"actions\":[{\"type\":\"run_script\","
                    "\"input\":{\"path\":\"%s\",\"args\":{\"gate\":%s,\"value\":\"%s\",\"payload\":\"{{event.payload}}"
                    "\",\"session\":\"{{event.session_id}}\"}}}]}",
                    path, with_gate ? "true" : "false", value) > 0);
    if (with_gate) {
        cJSON *root = cJSON_Parse(json), *actions = cJSON_GetObjectItem(root, "actions");
        cJSON *second = cJSON_Duplicate(cJSON_GetArrayItem(actions, 0), true);
        cJSON *args = cJSON_GetObjectItem(cJSON_GetObjectItem(second, "input"), "args");
        assert(cJSON_ReplaceItemInObject(args, "gate", cJSON_CreateFalse()));
        assert(cJSON_AddItemToArray(actions, second));
        free(json);
        json = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        assert(json);
    }
    return json;
}

static char *run(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *ctx, const char *code)
{
    claw_lua_job_id_t id;
    claw_lua_request_t request = {.code = code, .timeout_ms = 2000, .timeout_set = true};
    assert(claw_lua_runtime_submit(runtime, &request, ctx, id) == ESP_OK);
    claw_lua_job_snapshot_t out;
    assert(claw_lua_runtime_wait(runtime, id, ctx, 4000, &out) == ESP_OK);
    if (out.status != CLAW_LUA_JOB_DONE) {
        fprintf(stderr, "Lua failed: %s\n", out.json);
    }
    assert(out.status == CLAW_LUA_JOB_DONE);
    char *json = out.json;
    out.json = NULL;
    claw_lua_runtime_snapshot_free(&out);
    return json;
}

static void templates(void)
{
    claw_event_t e;
    event(&e, "template");
    cJSON *context = router_event_context(&e), *value = cJSON_CreateString("{{event.payload}}"), *out = NULL;
    assert(context && value);
    assert(router_render(value, context, &out) == ESP_OK && cJSON_IsObject(out));
    assert(cJSON_IsTrue(cJSON_GetObjectItem(out, "flag")));
    cJSON_Delete(out);
    cJSON_Delete(value);
    value = cJSON_CreateString("prefix {{event.payload}} suffix");
    assert(router_render(value, context, &out) == ESP_ERR_INVALID_ARG);
    cJSON_Delete(value);
    value = cJSON_CreateString("{{event.missing}}");
    assert(router_render(value, context, &out) == ESP_ERR_NOT_FOUND);
    cJSON_Delete(value);
    value = cJSON_CreateString("雪-{{event.session_id}}-{{event.source}}");
    assert(router_render(value, context, &out) == ESP_OK && !strcmp(out->valuestring, "雪-4294967295-sensor"));
    cJSON_Delete(value);
    cJSON_Delete(out);
    cJSON_Delete(context);
    cJSON *rule = cJSON_Parse("{\"match\":{\"text\":\"/session\",\"text_match_rule\":\"prefix\"}}");
    const char *remainder = NULL;
    assert(router_rule_matches(rule, &e, &remainder) && !strcmp(remainder, "new"));
    e.text = "/sessionnew";
    assert(!router_rule_matches(rule, &e, &remainder));
    e.text = " /session\tnew";
    assert(router_rule_matches(rule, &e, &remainder) && !strcmp(remainder, "new"));
    cJSON_Delete(rule);
    context = cJSON_Parse("{\"vars\":{\"value\":\"{{event.missing}}\"}}");
    value = cJSON_CreateString("{{vars.value}}");
    assert(router_render(value, context, &out) == ESP_OK && !strcmp(out->valuestring, "{{event.missing}}"));
    cJSON_Delete(context);
    cJSON_Delete(value);
    cJSON_Delete(out);
    char *large = malloc(ROUTER_MAX_ARGS_BYTES + 1);
    assert(large);
    memset(large, 'x', ROUTER_MAX_ARGS_BYTES);
    large[ROUTER_MAX_ARGS_BYTES] = 0;
    value = cJSON_CreateString(large);
    free(large);
    assert(router_render(value, NULL, &out) == ESP_ERR_INVALID_SIZE);
    cJSON_Delete(value);
}

typedef struct {
    claw_event_router_handle_t h;
    const char *json;
    uint64_t revision;
    esp_err_t result;
} edit_probe_t;
static void *held_edit(void *ctx)
{
    edit_probe_t *probe = ctx;
    probe->result = claw_event_router_replace_rules_json(probe->h, probe->json, probe->revision, &probe->revision);
    return NULL;
}

typedef struct {
    claw_event_router_action_context_t action;
    claw_event_router_result_t result;
    atomic_uint started, finished;
} deadline_probe_t;
static esp_err_t deadline_send(void *ctx, const claw_event_router_message_t *message,
                               const claw_event_router_action_context_t *action)
{
    deadline_probe_t *probe = ctx;
    if (!strcmp(message->message, "slow")) {
        probe->action = *action;
        atomic_fetch_add(&probe->started, 1);
    } else {
        assert(!strcmp(message->message, "after"));
        assert(!action->stop_requested(action->stop_ctx));
        atomic_fetch_add(&probe->started, 1);
        action->complete(ESP_OK, action->complete_ctx);
        // Simulate a descheduled coordinator after timely inline completion:
        // observing the completion later must not turn it into another timeout.
        usleep(30000);
    }
    return ESP_OK;
}

static void deadline_result(const claw_event_t *e, const claw_event_router_result_t *result, const claw_execution_context_t *execution, void *ctx)
{
    (void)execution;
    (void)e;
    deadline_probe_t *probe = ctx;
    probe->result = *result;
    atomic_fetch_add(&probe->finished, 1);
}

typedef struct {
    atomic_uint attempts, preceding, accepted, other, finished;
    atomic_bool release;
    int64_t deadline;
    claw_event_router_result_t result;
} retry_probe_t;
static esp_err_t retry_preceding(void *ctx, const claw_event_router_message_t *message,
                                 const claw_event_router_action_context_t *action)
{
    (void)message;
    retry_probe_t *probe = ctx;
    atomic_fetch_add(&probe->preceding, 1);
    action->complete(ESP_OK, action->complete_ctx);
    return ESP_OK;
}

static esp_err_t retry_input(void *ctx, const claw_event_router_input_t *input,
                             const claw_event_router_action_context_t *action)
{
    retry_probe_t *probe = ctx;
    if (!strcmp(input->text, "other")) {
        atomic_fetch_add(&probe->other, 1);
        action->complete(ESP_OK, action->complete_ctx);
        return ESP_OK;
    }
    if (!probe->deadline) {
        probe->deadline = action->execution->deadline_us;
    }
    assert(probe->deadline == action->execution->deadline_us);
    atomic_fetch_add(&probe->attempts, 1);
    if (!atomic_load(&probe->release)) {
        return ESP_ERR_NOT_FINISHED;
    }
    atomic_fetch_add(&probe->accepted, 1);
    action->complete(ESP_OK, action->complete_ctx);
    return ESP_OK;
}

static void retry_result(const claw_event_t *e, const claw_event_router_result_t *result, const claw_execution_context_t *execution, void *ctx)
{
    (void)execution;
    retry_probe_t *probe = ctx;
    if (strcmp(e->text, "other")) {
        probe->result = *result;
    }
    atomic_fetch_add(&probe->finished, 1);
}

static void test_native_retry(claw_lua_runtime_handle_t runtime, const char *path)
{
    file(path, "[{\"id\":\"retry\",\"actions\":["
         "{\"type\":\"im_send\",\"input\":{\"message\":\"once\"}},"
         "{\"type\":\"agent_input\",\"input\":{\"text\":\"{{event.text}}\"}}]}]");
    for (unsigned mode = 0; mode < 4; ++mode) {
        retry_probe_t *probe = calloc(1, sizeof(*probe));
        assert(probe);
        claw_event_router_handle_t h;
        claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
        config.runtime = runtime;
        config.rules_path = path;
        config.im_send = retry_preceding;
        config.agent_input = retry_input;
        config.action_ctx = probe;
        config.on_result = retry_result;
        config.user_ctx = probe;
        config.max_active_events = 1;
        config.script_timeout_ms = 300;
        config.event_timeout_ms = 5000;
        assert(claw_event_router_create(&config, &h) == ESP_OK);
        assert(claw_event_router_start(h) == ESP_OK);
        claw_event_t e;
        event(&e, "retry-busy");
        e.text = "busy";
        e.session_id = 1;
        const claw_execution_context_t ctx = {
            .source = CLAW_EXECUTION_ROUTER, .principal = "retry-test", .session_id = 1
        };
        assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
        wait_count(&probe->attempts, 2);
        event(&e, "retry-other");
        e.text = "other";
        e.session_id = 2;
        claw_execution_context_t other_ctx = ctx;
        other_ctx.session_id = 2;
        assert(claw_event_router_publish(h, &e, &other_ctx) == ESP_OK);
        wait_count(&probe->other, 1); // A busy key cannot stall other sessions.
        if (mode == 0) {
            atomic_store(&probe->release, true);
        } else if (mode == 2) {
            assert(claw_event_router_cancel_event(h, "retry-busy", &ctx) == ESP_OK);
        } else if (mode == 3) {
            assert(claw_event_router_stop(h, 1000) == ESP_OK);
        }
        wait_count(&probe->finished, 2);
        assert(probe->result.action_count == 2); // No recount/replay of earlier actions.
        assert(atomic_load(&probe->preceding) == 2);
        assert(atomic_load(&probe->accepted) == (mode == 0 ? 1u : 0u));
        assert(atomic_load(&probe->attempts) < 40); // Bounded cooperative backoff.
        assert(probe->result.last_error == (mode == 0 ? ESP_OK : mode == 1 ? ESP_ERR_TIMEOUT : ESP_ERR_INVALID_STATE));
        assert(probe->result.failed_actions == (mode == 1 ? 1u : 0u));
        assert(claw_event_router_stop(h, 1000) == ESP_OK);
        claw_event_router_stats_t stats;
        assert(claw_event_router_get_stats(h, &stats) == ESP_OK);
        assert(!stats.active && !stats.queued && !stats.admitted_count && !stats.admitted_bytes);
        assert(claw_event_router_delete(h) == ESP_OK);
        free(probe);
    }
}

static esp_err_t command_admission(void *ctx, const claw_execution_context_t *ingress, const char *rule_id,
                                   const char *app, const char *name, const char *json, claw_router_command_id_t id)
{
    deadline_probe_t *probe = ctx;
    assert(ingress->source == CLAW_EXECUTION_ROUTER && !strcmp(ingress->principal, "button"));
    assert(!strcmp(rule_id, "press") && !strcmp(app, "player") && !strcmp(name, "pause"));
    assert(!strcmp(json, "{\"from\":\"button\"}") && id);
    strcpy(id, "0000000000000001");
    atomic_fetch_add(&probe->started, 1);
    return ESP_OK;
}

static void test_app_command(claw_lua_runtime_handle_t runtime, const char *path)
{
    file(path, "[{\"id\":\"press\",\"actions\":[{\"type\":\"app_command\",\"input\":{\"app_id\":\"player\","
         "\"command\":\"pause\",\"payload\":{\"from\":\"button\"},\"reply\":true}}]}]");
    deadline_probe_t probe = {0};
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.app_command = command_admission;
    config.action_ctx = config.user_ctx = &probe;
    config.on_result = deadline_result;
    claw_event_router_handle_t h;
    assert(claw_event_router_create(&config, &h) == ESP_OK && claw_event_router_start(h) == ESP_OK);
    claw_event_t e;
    event(&e, "native-button");
    assert(claw_event_router_publish_native(h, &e, "button") == ESP_OK);
    wait_count(&probe.finished, 1);
    assert(!probe.result.failed_actions && probe.result.command_count == 1);
    assert(!strcmp(probe.result.command_ids[0], "0000000000000001"));
    event(&e, "script-button");
    const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "button", .session_id = e.session_id};
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&probe.finished, 2);
    assert(probe.result.last_error == ESP_ERR_NOT_ALLOWED && !probe.result.command_count);
    assert(atomic_load(&probe.started) == 1);
    assert(claw_event_router_stop(h, 3000) == ESP_OK && claw_event_router_delete(h) == ESP_OK);
}

static void test_native_deadline(claw_lua_runtime_handle_t runtime, const char *path)
{
    file(path, "[{\"id\":\"deadline\",\"actions\":["
         "{\"type\":\"im_send\",\"fail_open\":true,\"input\":{\"message\":\"slow\"}},"
         "{\"type\":\"im_send\",\"input\":{\"message\":\"after\"}}]}]");
    deadline_probe_t probe = {0};
    claw_event_router_handle_t h;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.im_send = deadline_send;
    config.action_ctx = &probe;
    config.on_result = deadline_result;
    config.user_ctx = &probe;
    config.script_timeout_ms = 20;
    config.event_timeout_ms = 5000;
    assert(claw_event_router_create(&config, &h) == ESP_OK);
    assert(claw_event_router_start(h) == ESP_OK);
    claw_event_t e;
    event(&e, "late-success");
    const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "deadline-test"};
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&probe.started, 1);
    while (esp_timer_get_time() < probe.action.execution->deadline_us) {
        usleep(1000);
    }
    assert(probe.action.stop_requested(probe.action.stop_ctx));
    claw_event_router_stats_t stats;
    assert(claw_event_router_get_stats(h, &stats) == ESP_OK && stats.admitted_count == 1);
    assert(!atomic_load(&probe.finished) && atomic_load(&probe.started) == 1);
    // A non-cooperative SDK still owns the slot until its real completion.
    probe.action.complete(ESP_OK, probe.action.complete_ctx);
    wait_count(&probe.finished, 1);
    assert(probe.result.failed_actions == 1 && probe.result.last_error == ESP_ERR_TIMEOUT);
    assert(probe.result.action_count == 2 && atomic_load(&probe.started) == 2);
    assert(claw_event_router_stop(h, 3000) == ESP_OK);
    assert(claw_event_router_get_stats(h, &stats) == ESP_OK && !stats.admitted_count && !stats.admitted_bytes);
    assert(claw_event_router_delete(h) == ESP_OK);
}

static void test_lanes(claw_lua_runtime_handle_t runtime, const char *path)
{
    const char *rules = "[{\"id\":\"native\",\"ack\":\"ack {{event.source_channel}}\",\"actions\":["
                        "{\"type\":\"im_send\",\"input\":{\"message\":\"{{event.text}}\"}}]}]";
    file(path, rules);
    size_t budget = 3 * (sizeof(router_event_t) + sizeof(router_execution_t)) + 512;
    claw_event_router_handle_t h;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.im_send = lane_send;
    config.max_active_events = 2;
    config.max_rule_snapshots = 2;
    config.max_event_bytes = budget;
    config.event_timeout_ms = 5000;
    assert(claw_event_router_create(&config, &h) == ESP_OK);
    assert(claw_event_router_start(h) == ESP_OK);
    assert(claw_event_router_add_rule_json(h,
                                           "{\"id\":\"bad\",\"actions\":[{\"type\":\"im_send\",\"input\":{\"message\":\"x\",\"channel\":{}}}]}"
                                          ) == ESP_ERR_INVALID_ARG);
    assert(claw_event_router_add_rule_json(h,
                                           "{\"id\":\"bad\",\"actions\":[{\"type\":\"agent_input\",\"input\":{\"text\":\"x\",\"session_id\":-1}}]}"
                                          ) == ESP_ERR_INVALID_ARG);
    claw_execution_context_t a = {.source = CLAW_EXECUTION_ROUTER, .principal = "host", .session_id = 1};
    claw_execution_context_t b = a;
    b.session_id = 2;
    claw_event_t *e = calloc(1, sizeof(*e));
    assert(e);
    event(e, "blocked"); e->text = "blocked";
    assert(claw_event_router_publish(h, e, &a) == ESP_OK);
    wait_count(&lane_blocked, 1);
    uint64_t revision, next;
    char *json;
    assert(claw_event_router_read_rules(h, &json, &revision) == ESP_OK);
    assert(revision == blocked_revision);
    assert(claw_event_router_replace_rules_json(h, json, revision, &next) == ESP_OK && next != revision);
    assert(claw_event_router_replace_rules_json(h, json, revision, &revision) == ESP_ERR_INVALID_STATE);
    assert(claw_event_router_replace_rules_json(h, json, next, &revision) == ESP_ERR_NO_MEM);
    claw_event_router_stats_t stats;
    assert(claw_event_router_get_stats(h, &stats) == ESP_OK && stats.snapshots == 2 && stats.revision == next);
    event(e, "same"); e->text = "same"; e->session_id = 999; // Cannot forge scheduling authority.
    assert(claw_event_router_publish(h, e, &a) == ESP_OK);
    event(e, "other"); e->text = "other";
    assert(claw_event_router_publish(h, e, &b) == ESP_OK);
    wait_count(&lane_other, 1);
    assert(other_revision == next && !atomic_load(&lane_same));
    assert(claw_event_router_cancel_event(h, "blocked", &a) == ESP_OK);
    assert(blocked_action.stop_requested(blocked_action.stop_ctx));
    blocked_action.complete(ESP_OK, blocked_action.complete_ctx);
    wait_count(&lane_same, 1);
    for (unsigned i = 0; i < 3000; i++) {
        assert(claw_event_router_get_stats(h, &stats) == ESP_OK);
        if (!stats.admitted_count) {
            break;
        }
        usleep(1000);
    }
    assert(!stats.admitted_count && !stats.admitted_bytes && stats.snapshots == 1);
    char *large = malloc(budget + 1);
    assert(large); memset(large, 'x', budget); large[budget] = 0;
    event(e, "oversize"); e->text = large;
    assert(claw_event_router_publish(h, e, &a) == CLAW_LUA_ERR_BUSY);
    free(large);
    atomic_store(&fail_rename, 2);
    assert(claw_event_router_replace_rules_json(h, json, next, &revision) == ESP_FAIL);
    atomic_store(&fail_rename, 0);
    assert(claw_event_router_get_stats(h, &stats) == ESP_OK && stats.revision == next && stats.snapshots == 1);
    assert(claw_event_router_replace_rules_json(h, json, next, &revision) == ESP_OK);
    edit_probe_t probe = {.h = h, .json = json, .revision = revision};
    atomic_store(&hold_rename, true);
    pthread_t editor;
    assert(!pthread_create(&editor, NULL, held_edit, &probe));
    for (unsigned i = 0; i < 3000 && !atomic_load(&rename_entered); i++) {
        usleep(1000);
    }
    assert(atomic_load(&rename_entered));
    assert(claw_event_router_stop(h, 10) == ESP_ERR_TIMEOUT);
    assert(claw_event_router_delete(h) == ESP_ERR_INVALID_STATE);
    atomic_store(&release_rename, true);
    assert(!pthread_join(editor, NULL));
    assert(probe.result == ESP_OK);
    atomic_store(&hold_rename, false);
    assert(claw_event_router_stop(h, 3000) == ESP_OK);
    assert(claw_event_router_replace_rules_json(h, json, revision, &next) == ESP_ERR_INVALID_STATE);
    assert(claw_event_router_delete(h) == ESP_OK);
    free(json); free(e);
}

static atomic_uint cleanup_started;
static claw_event_router_action_context_t cleanup_action;
static esp_err_t cleanup_send(void *ctx, const claw_event_router_message_t *message,
                              const claw_event_router_action_context_t *action)
{
    (void)ctx;
    (void)message;
    cleanup_action = *action;
    atomic_fetch_add(&cleanup_started, 1);
    return ESP_OK;
}

static void test_terminal_queue(claw_lua_runtime_handle_t runtime, const char *path)
{
    file(path, "[{\"id\":\"cleanup\",\"actions\":[{\"type\":\"im_send\",\"input\":{\"message\":\"hold\"}}]}]");
    claw_event_router_handle_t h;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.im_send = cleanup_send;
    config.max_active_events = 1;
    config.event_queue_len = 1;
    config.event_timeout_ms = 5000;
    assert(claw_event_router_create(&config, &h) == ESP_OK);
    assert(claw_event_router_start(h) == ESP_OK);
    claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "cleanup", .session_id = 1};
    claw_event_t e;
    event(&e, "cleanup-active");
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&cleanup_started, 1);
    for (unsigned cancel = 0; cancel < 2; cancel++) {
        event(&e, cancel ? "cleanup-cancelled" : "cleanup-expired");
        ctx.deadline_us = cancel ? 0 : esp_timer_get_time() + 20000;
        assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
        if (cancel) {
            assert(claw_event_router_cancel_event(h, e.event_id, &ctx) == ESP_OK);
        }
        claw_event_router_stats_t stats;
        int64_t until = esp_timer_get_time() + 1000000;
        do {
            assert(claw_event_router_get_stats(h, &stats) == ESP_OK);
            if (!stats.queued && stats.admitted_count == 1) {
                break;
            }
            usleep(1000);
        } while (esp_timer_get_time() < until);
        assert(!stats.queued && stats.active == 1 && stats.admitted_count == 1);
    }
    cleanup_action.complete(ESP_OK, cleanup_action.complete_ctx);
    assert(claw_event_router_stop(h, 3000) == ESP_OK);
    assert(claw_event_router_delete(h) == ESP_OK);
}

typedef struct {
    atomic_bool entered, released;
    atomic_uint calls;
} result_probe_t;
static void slow_result(const claw_event_t *e, const claw_event_router_result_t *r, const claw_execution_context_t *execution, void *ctx)
{
    (void)execution;
    (void)e;
    (void)r;
    result_probe_t *p = ctx;
    atomic_store(&p->entered, true);
    while (!atomic_load(&p->released)) {
        usleep(1000);
    }
}

static esp_err_t record_send(void *ctx, const claw_event_router_message_t *m,
                             const claw_event_router_action_context_t *a)
{
    (void)m;
    result_probe_t *p = ctx;
    atomic_fetch_add(&p->calls, 1);
    a->complete(ESP_OK, a->complete_ctx);
    return ESP_OK;
}

static void test_result_isolation(claw_lua_runtime_handle_t runtime, const char *path)
{
    file(path, "[{\"id\":\"result\",\"actions\":[{\"type\":\"im_send\",\"input\":{\"message\":\"ok\"}}]}]");
    result_probe_t probe = {0};
    claw_event_router_handle_t h;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.im_send = record_send;
    config.action_ctx = &probe;
    config.on_result = slow_result;
    config.user_ctx = &probe;
    config.result_history_len = 1;
    assert(claw_event_router_create(&config, &h) == ESP_OK);
    assert(claw_event_router_start(h) == ESP_OK);
    claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "result", .session_id = 1};
    claw_event_t e;
    event(&e, "slow-result");
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    int64_t until = esp_timer_get_time() + 1000000;
    while (!atomic_load(&probe.entered) && esp_timer_get_time() < until) {
        usleep(1000);
    }
    assert(atomic_load(&probe.entered));
    event(&e, "independent-action");
    ctx.session_id = 2;
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&probe.calls, 2);
    claw_event_router_result_t *receipt = calloc(1, sizeof(*receipt));
    assert(receipt);
    int64_t finish = esp_timer_get_time() + 1000000;
    while (claw_event_router_get_event_result(h, "independent-action", &ctx, receipt) == ESP_ERR_NOT_FINISHED &&
            esp_timer_get_time() < finish) {
        usleep(1000);
    }
    assert(claw_event_router_get_event_result(h, "slow-result", &ctx, receipt) == ESP_OK);
    event(&e, "slow-result");
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_ERR_INVALID_STATE);
    free(receipt);
    assert(claw_event_router_stop(h, 5) == ESP_ERR_TIMEOUT);
    atomic_store(&probe.released, true);
    assert(claw_event_router_stop(h, 3000) == ESP_OK);
    assert(claw_event_router_delete(h) == ESP_OK);
}

typedef struct {
    atomic_uint first, same, other;
    atomic_bool released;
    claw_event_router_action_context_t action;
} resource_probe_t;
static esp_err_t target_input(void *ctx, const claw_event_router_input_t *input,
                              const claw_event_router_action_context_t *action)
{
    resource_probe_t *p = ctx;
    if (!strcmp(input->text, "hold")) {
        assert(input->session_id == 42);
        p->action = *action;
        atomic_fetch_add(&p->first, 1);
        return ESP_OK;
    }
    if (input->session_id == 42) {
        assert(atomic_load(&p->released));
        atomic_fetch_add(&p->same, 1);
    } else {
        assert(input->session_id == 43);
        atomic_fetch_add(&p->other, 1);
    }
    action->complete(ESP_OK, action->complete_ctx);
    return ESP_OK;
}

static void test_target_order(claw_lua_runtime_handle_t runtime, const char *path)
{
    file(path, "[{\"id\":\"target\",\"actions\":[{\"type\":\"agent_input\",\"input\":{"
         "\"session_id\":\"{{event.session_id}}\",\"text\":\"{{event.text}}\"}}]}]");
    resource_probe_t *probe = calloc(1, sizeof(*probe));
    assert(probe);
    claw_event_router_handle_t h;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.agent_input = target_input;
    config.action_ctx = probe;
    config.max_active_events = 2;
    assert(claw_event_router_create(&config, &h) == ESP_OK);
    assert(claw_event_router_start(h) == ESP_OK);
    claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "targets", .session_id = 1};
    claw_event_t e;
    event(&e, "target-first"); e.text = "hold"; e.session_id = 42;
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&probe->first, 1);
    event(&e, "target-same"); e.text = "same"; e.session_id = 42; ctx.session_id = 2;
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    event(&e, "target-other"); e.text = "other"; e.session_id = 43; ctx.session_id = 3;
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&probe->other, 1);
    assert(!atomic_load(&probe->same));
    atomic_store(&probe->released, true);
    probe->action.complete(ESP_OK, probe->action.complete_ctx);
    wait_count(&probe->same, 1);
    assert(claw_event_router_stop(h, 3000) == ESP_OK);
    assert(claw_event_router_delete(h) == ESP_OK);
    free(probe);
}

static atomic_uint relay_calls, relay_terminal;
static int relay(lua_State *L)
{
    const claw_execution_context_t *ctx = claw_lua_runtime_context(L);
    unsigned call = atomic_fetch_add(&relay_calls, 1) + 1;
    assert(ctx->event_hops == call);
    assert(ctx->event_lane && !strcmp(ctx->event_lane, "causal-chain"));
    lua_pushboolean(L, true);
    return 1;
}

static int relay_open(lua_State *L)
{
    static const luaL_Reg functions[] = {{"next", relay}, {NULL, NULL}};
    luaL_newlib(L, functions);
    return 1;
}

static void relay_result(const claw_event_t *event, const claw_event_router_result_t *result,
                         const claw_execution_context_t *ctx, void *user)
{
    (void)event; (void)user;
    if (ctx->event_hops == ROUTER_MAX_HOPS) {
        assert(result->failed_actions == 1 && result->last_error != ESP_OK);
        atomic_fetch_add(&relay_terminal, 1);
    }
}

static void test_causal_depth(const claw_lua_runtime_config_t *runtime_config, const char *path, const char *script)
{
    claw_lua_runtime_handle_t runtime;
    assert(claw_lua_runtime_create(runtime_config, &runtime) == ESP_OK);
    file(script, "assert(require('relay').next()); local r,e=require('event_publisher').publish{"
         "source='sensor',event_type='sample'}; assert(r,e and e.message); return true");
    char *json;
    assert(asprintf(&json, "[{\"id\":\"relay\",\"actions\":[{\"type\":\"run_script\","
                    "\"input\":{\"path\":\"%s\"}}]}]", script) > 0);
    file(path, json); free(json);
    claw_event_router_handle_t h;
    claw_event_router_config_t config = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    config.runtime = runtime;
    config.rules_path = path;
    config.on_result = relay_result;
    assert(claw_event_router_create(&config, &h) == ESP_OK);
    assert(lua_module_event_publisher_register(runtime, h) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "relay", relay_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    assert(claw_event_router_start(h) == ESP_OK);
    claw_event_t e;
    event(&e, "relay-root");
    const claw_execution_context_t ctx = {.source = CLAW_EXECUTION_ROUTER, .principal = "relay", .event_lane = "causal-chain"};
    assert(claw_event_router_publish(h, &e, &ctx) == ESP_OK);
    wait_count(&relay_terminal, 1);
    assert(atomic_load(&relay_calls) == ROUTER_MAX_HOPS + 1);
    assert(claw_event_router_stop(h, 3000) == ESP_OK);
    assert(claw_lua_runtime_stop(runtime, 3000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(claw_event_router_delete(h) == ESP_OK);
}

static esp_console_cmd_t console_command;
static char emitted[96];
esp_err_t esp_console_cmd_register(const esp_console_cmd_t *command)
{
    console_command = *command;
    return ESP_OK;
}

static esp_err_t emit_message(const char *source, const char *channel, const char *chat_id, const char *text, void *ctx)
{
    assert(ctx == (void *)7);
    snprintf(emitted, sizeof(emitted), "%s/%s/%s/%s", source, channel, chat_id, text);
    return ESP_OK;
}

static int run_auto(int argc, char **argv)
{
    return console_command.func_w_context(console_command.context, argc, argv);
}

// The `auto` command maps subcommands to router calls and the injected IM hook.
static void check_console(void)
{
    claw_event_router_console_config_t console = {.router = router};
    assert(claw_event_router_console_register(&(claw_event_router_console_config_t) {
        0
    }) == ESP_ERR_INVALID_ARG);
    assert(claw_event_router_console_register(&console) == ESP_OK && !strcmp(console_command.command, "auto"));
    assert(run_auto(1, (char *[]) {"auto"}) == 1);
    assert(run_auto(2, (char *[]) {
        "auto", "bogus"
    }) == 1);
    assert(run_auto(2, (char *[]) {
        "auto", "rules"
    }) == 0);
    assert(run_auto(3, (char *[]) {
        "auto", "rule", "missing"
    }) == 1);
    assert(run_auto(3, (char *[]) {
        "auto", "add_rule", "{}"
    }) == 1);
    assert(run_auto(3, (char *[]) {
        "auto", "delete_rule", "missing"
    }) == 1);
    assert(run_auto(6, (char *[]) {
        "auto", "emit_trigger", "cli", "type", "key", "[1]"
    }) == 1);
    char *message[] = {"auto", "emit_message", "cli", "web", "chat", "hello", "world"};
    assert(run_auto(7, message) == 1);
    console.emit_message = emit_message;
    console.emit_message_ctx = (void *)7;
    assert(run_auto(7, message) == 0 && !strcmp(emitted, "cli/web/chat/hello world"));
}

int main(int argc, char **argv)
{
    templates();
    assert(argc == 2);
    mount_root = argv[1];
    setvbuf(stdout, NULL, _IONBF, 0);
    char *data, *system, *results, *rules, *recovery, *script, *backup;
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0);
    assert(asprintf(&rules, "%s/router/rules.json", data) > 0);
    assert(asprintf(&recovery, "%s/recovery.json", system) > 0);
    assert(asprintf(&script, "%s/probe.lua", system) > 0);
    assert(asprintf(&backup, "%s.bak", rules) > 0);
    assert(!mkdir(data, 0755));
    assert(!mkdir(system, 0755));
    file(recovery, "[]");
    file(
        script,
        "local p=require('probe'); if args.gate then p.gate() end; assert(args.payload.number==7 and args.payload.flag "
        "and args.payload.items[2]=='雪'); assert(args.session=='4294967295'); p.record(args.value); return true");
    claw_lua_runtime_handle_t runtime;
    claw_lua_runtime_config_t config = {.system_root = system,
                                        .data_root = data,
                                        .results_dir = results,
                                        .max_jobs = 16,
                                        .max_concurrent = 1,
                                        .default_timeout_ms = 2000,
                                        .max_script_bytes = 65536,
                                        .max_args_bytes = 65536,
                                        .max_vm_bytes = 512 * 1024,
                                        .max_result_bytes = 32768,
                                        .max_inline_result_bytes = 16384,
                                        .log_bytes = 256,
                                        .result_storage_bytes = 65536,
                                        .result_ttl_seconds = 600,
                                        .task_stack_bytes = 16384,
                                        .max_nested_depth = 4
                                       };
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    claw_event_router_config_t options = CLAW_EVENT_ROUTER_DEFAULT_CONFIG();
    options.runtime = runtime;
    options.rules_path = rules;
    options.recovery_rules_path = recovery;
    options.event_queue_len = 2;
    options.max_active_events = 1;
    options.event_timeout_ms = 2000;
    options.script_timeout_ms = 1000;
    options.im_send = native_send;
    options.on_result = on_result;
    // Unusable rules at startup are set aside and replaced by the recovery defaults.
    char *router_dir, *corrupt, *loaded = NULL, quarantined[16] = {0};
    assert(asprintf(&router_dir, "%s/router", data) > 0);
    assert(asprintf(&corrupt, "%s.corrupt", rules) > 0);
    assert(!mkdir(router_dir, 0755));
    file(rules, "[broken");
    assert(claw_event_router_create(&options, &router) == ESP_OK);
    assert(claw_event_router_list_rules_json(router, &loaded) == ESP_OK && !strcmp(loaded, "[]"));
    FILE *f = fopen(corrupt, "rb");
    assert(f && fread(quarantined, 1, sizeof(quarantined) - 1, f) == strlen("[broken") && !fclose(f));
    assert(!strcmp(quarantined, "[broken"));
    free(loaded); free(corrupt); free(router_dir);
    assert(lua_module_router_register(runtime, router) == ESP_OK);
    assert(lua_module_event_publisher_register(runtime, router) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "probe", probe_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    assert(claw_event_router_start(router) == ESP_OK);
    check_console();
    const claw_execution_context_t host = {.source = CLAW_EXECUTION_ROUTER, .principal = "ingress", .session_id = 42};
    const claw_execution_context_t model = {.source = CLAW_EXECUTION_MODEL, .principal = "agent:9", .session_id = 12};
    const claw_execution_context_t other = {
        .source = CLAW_EXECUTION_MODEL, .principal = "agent:other", .session_id = 12
    };
    assert(claw_event_router_add_rule_json(router, "{\"id\":\"x\",\"actions\":[{\"type\":\"call_cap\"}]}") ==
           ESP_ERR_INVALID_ARG);
    assert(claw_event_router_add_rule_json(router, "{\"id\":\"x\",\"id\":\"y\",\"actions\":[{\"type\":\"drop\"}]}") ==
           ESP_ERR_INVALID_ARG);
    assert(claw_event_router_add_rule_json(
               router, "{\"id\":\"x\",\"match\":{\"source_cap\":\"x\"},\"actions\":[{\"type\":\"drop\"}]}") ==
           ESP_ERR_INVALID_ARG);
    char *old = rule(script, true, "old"), *updated = rule(script, false, "new");
    assert(claw_event_router_add_rule_json(router, old) == ESP_OK);
    assert(claw_event_router_add_rule_json(router, old) == ESP_ERR_INVALID_STATE);
    claw_event_t e;
    event(&e, "first");
    assert(claw_event_router_publish(router, &e, &host) == ESP_OK);
    await_gate();
    // Rules can change while Lua is blocked; the current event retains old args.
    assert(claw_event_router_update_rule_json(router, updated) == ESP_OK);
    event(&e, "second");
    assert(claw_event_router_publish(router, &e, &model) == ESP_OK);
    event(&e, "third");
    assert(claw_event_router_publish(router, &e, &other) == ESP_OK);
    event(&e, "full");
    assert(claw_event_router_publish(router, &e, &host) == CLAW_LUA_ERR_BUSY);
    claw_event_router_result_t *receipt = calloc(1, sizeof(*receipt));
    assert(receipt);
    assert(claw_event_router_get_event_result(router, "second", &model, receipt) == ESP_ERR_NOT_FINISHED);
    assert(claw_event_router_get_event_result(router, "third", &model, receipt) == ESP_ERR_NOT_FOUND);
    assert(claw_event_router_cancel_event(router, "third", &model) == ESP_ERR_NOT_FOUND);
    size_t purged = 0;
    assert(claw_event_router_purge_queue(router, "sample", "sensor", &other, &purged) == ESP_OK && purged == 1);
    assert(claw_event_router_purge_queue(router, "sample", "sensor", &other, &purged) == ESP_OK && purged == 0);
    esp_err_t cancelled_again = claw_event_router_cancel_event(router, "third", &other);
    assert(cancelled_again == ESP_OK || cancelled_again == ESP_ERR_NOT_FOUND);
    atomic_store(&gate_release, true);
    wait_count(&callbacks, 3);
    assert(atomic_load(&observed) == 3);
    assert(claw_event_router_get_event_result(router, "second", &model, receipt) == ESP_OK);
    assert(!strcmp(receipt->event_id, "second") && receipt->last_error == ESP_OK);
    assert(claw_event_router_get_event_result(router, "second", &other, receipt) == ESP_ERR_NOT_FOUND);
    event(&e, "second");
    assert(claw_event_router_publish(router, &e, &model) == ESP_ERR_INVALID_STATE);
    free(receipt);
    pthread_mutex_lock(&result_lock);
    assert(!strcmp(last_value, "new"));
    assert(seen_source == CLAW_EXECUTION_MODEL && seen_session == 12 && !strcmp(seen_principal, "agent:9"));
    pthread_mutex_unlock(&result_lock);
    char *before = NULL, *after = NULL;
    assert(claw_event_router_list_rules_json(router, &before) == ESP_OK);
    atomic_store(&fail_rename, 3); // fail installing .tmp after committed file moved to .bak
    assert(claw_event_router_update_rule_json(router, old) != ESP_OK);
    assert(claw_event_router_reload(router) == ESP_OK);
    assert(claw_event_router_list_rules_json(router, &after) == ESP_OK);
    assert(!strcmp(before, after));
    free(after);
    // Crash recovery restores only a validated backup; corrupt DATA is not replaced.
    assert(!rename(rules, backup));
    assert(claw_event_router_reload(router) == ESP_OK);
    file(rules, "[broken");
    assert(claw_event_router_reload(router) == ESP_ERR_INVALID_ARG);
    assert(claw_event_router_list_rules_json(router, &after) == ESP_OK);
    assert(!strcmp(before, after));
    free(after);
    file(rules, before);
    free(before);
    char *output = run(runtime, &model,
                       "local r=require('router'); assert(r.get('test').id=='test'); local ok,e=r.get('missing'); "
                       "assert(not ok and e.code=='not_found'); local p=require('event_publisher'); local "
                       "receipt,err=p.publish{source='agent',event_type='unmatched',session_id='4294967295',chat_id='"
                       "forged',payload={ok=true}}; assert(receipt,err and err.message); return receipt.status");
    assert(strstr(output, "accepted"));
    free(output);
    wait_count(&callbacks, 4);
    file(script, "return nil, {code='test_failure', message='expected'}");
    event(&e, "failure");
    assert(claw_event_router_publish(router, &e, &host) == ESP_OK);
    wait_count(&callbacks, 5);
    pthread_mutex_lock(&result_lock);
    assert(latest.last_error != ESP_OK && latest.failed_actions == 1);
    pthread_mutex_unlock(&result_lock);
    cJSON *permissive = cJSON_Parse(updated), *actions = cJSON_GetObjectItem(permissive, "actions");
    assert(cJSON_AddBoolToObject(cJSON_GetArrayItem(actions, 0), "fail_open", true));
    cJSON *drop = cJSON_Parse("{\"type\":\"drop\"}");
    assert(cJSON_AddItemToArray(actions, drop));
    char *permissive_json = cJSON_PrintUnformatted(permissive);
    cJSON_Delete(permissive);
    assert(permissive_json);
    assert(claw_event_router_update_rule_json(router, permissive_json) == ESP_OK);
    free(permissive_json);
    event(&e, "fail-open");
    assert(claw_event_router_publish(router, &e, &host) == ESP_OK);
    wait_count(&callbacks, 6);
    pthread_mutex_lock(&result_lock);
    assert(latest.route == CLAW_EVENT_ROUTER_DROPPED && latest.failed_actions == 1 && latest.action_count == 2);
    pthread_mutex_unlock(&result_lock);
    assert(claw_event_router_update_rule_json(router,
                                              "{\"id\":\"test\",\"actions\":["
                                              "{\"type\":\"im_send\",\"input\":{\"message\":\"{{event.text}}\"}},"
                                              "{\"type\":\"im_send\",\"input\":{\"message\":\"reject\"},\"fail_open\":true},"
                                              "{\"type\":\"drop\"}]}") == ESP_OK);
    event(&e, "native-inline");
    assert(claw_event_router_publish(router, &e, &host) == ESP_OK);
    wait_count(&callbacks, 7);
    assert(atomic_load(&native_calls) == 2);
    pthread_mutex_lock(&result_lock);
    assert(latest.route == CLAW_EVENT_ROUTER_DROPPED && latest.failed_actions == 1 && latest.action_count == 3);
    pthread_mutex_unlock(&result_lock);
    file(script, "local p=require('probe'); if args.gate then p.gate() end; p.record(args.value); return true");
    // Active cancellation stays owned and terminal stop retains a blocked native call.
    atomic_store(&gate_release, false);
    atomic_store(&gate_entered, false);
    assert(claw_event_router_update_rule_json(router, old) == ESP_OK);
    event(&e, "last");
    assert(claw_event_router_publish(router, &e, &host) == ESP_OK);
    await_gate();
    assert(claw_event_router_cancel_event(router, "last", &model) == ESP_ERR_NOT_FOUND);
    assert(claw_event_router_stop(router, 10) == ESP_ERR_TIMEOUT);
    assert(claw_event_router_delete(router) == ESP_ERR_INVALID_STATE);
    assert(claw_event_router_publish(router, &e, &host) == ESP_ERR_INVALID_STATE);
    atomic_store(&gate_release, true);
    assert(claw_event_router_stop(router, 3000) == ESP_OK);
    assert(claw_event_router_start(router) == ESP_ERR_INVALID_STATE);
    test_causal_depth(&config, rules, script);
    test_target_order(runtime, rules);
    test_result_isolation(runtime, rules);
    test_terminal_queue(runtime, rules);
    test_lanes(runtime, rules);
    test_native_deadline(runtime, rules);
    test_app_command(runtime, rules);
    test_native_retry(runtime, rules);
    assert(claw_lua_runtime_stop(runtime, 3000) == ESP_OK);
    assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(claw_event_router_delete(router) == ESP_OK);
    free(old);
    free(updated);
    free(data);
    free(system);
    free(results);
    free(rules);
    free(recovery);
    free(script);
    free(backup);
    puts("PASS: live Lua router integration");
}
