#include "router_internal.h"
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
static claw_event_router_handle_t router;
static pthread_mutex_t result_lock = PTHREAD_MUTEX_INITIALIZER;
static claw_event_router_result_t latest;
static claw_execution_source_t seen_source;
static uint64_t seen_session;
static char seen_principal[128];
static char last_value[100];
int __real_rename(const char *, const char *);
int __wrap_rename(const char *from, const char *to)
{
    int fail = atomic_load(&fail_rename);
    if (fail > 0 && atomic_fetch_sub(&fail_rename, 1) == 1) {
        errno = EIO;
        return -1;
    }
    return __real_rename(from, to);
}
static int gate(lua_State *L)
{
    (void)L;
    atomic_store(&gate_entered, true);
    while (!atomic_load(&gate_release))
        usleep(1000);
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
static void on_result(const claw_event_t *event, const claw_event_router_result_t *result, void *ctx)
{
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
    while (atomic_load(counter) < n && esp_timer_get_time() < deadline)
        usleep(1000);
    assert(atomic_load(counter) >= n);
}
static void await_gate(void)
{
    int64_t deadline = esp_timer_get_time() + 3000000;
    while (!atomic_load(&gate_entered) && esp_timer_get_time() < deadline)
        usleep(1000);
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
    if (out.status != CLAW_LUA_JOB_DONE)
        fprintf(stderr, "Lua failed: %s\n", out.json);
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
int main(int argc, char **argv)
{
    templates();
    assert(argc == 2);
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
                                        .max_nested_depth = 4};
    assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
    claw_event_router_config_t options = {.runtime = runtime,
                                          .rules_path = rules,
                                          .recovery_rules_path = recovery,
                                          .event_queue_len = 2,
                                          .event_timeout_ms = 2000,
                                          .script_timeout_ms = 1000,
                                          .on_result = on_result};
    assert(claw_event_router_create(&options, &router) == ESP_OK);
    assert(lua_module_router_register(runtime, router) == ESP_OK);
    assert(lua_module_event_publisher_register(runtime, router) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "probe", probe_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    assert(claw_event_router_start(router) == ESP_OK);
    const claw_execution_context_t host = {.source = CLAW_EXECUTION_ROUTER, .principal = "ingress", .session_id = 42};
    const claw_execution_context_t model = {.source = CLAW_EXECUTION_MODEL, .principal = "agent:9", .session_id = 12};
    const claw_execution_context_t other = {
        .source = CLAW_EXECUTION_MODEL, .principal = "agent:other", .session_id = 12};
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
    assert(claw_event_router_cancel_event(router, "third", &model) == ESP_ERR_NOT_FOUND);
    size_t purged = 0;
    assert(claw_event_router_purge_queue(router, "sample", "sensor", &other, &purged) == ESP_OK && purged == 1);
    assert(claw_event_router_purge_queue(router, "sample", "sensor", &other, &purged) == ESP_OK && purged == 0);
    assert(claw_event_router_cancel_event(router, "third", &other) == ESP_OK);
    atomic_store(&gate_release, true);
    wait_count(&callbacks, 3);
    assert(atomic_load(&observed) == 3);
    pthread_mutex_lock(&result_lock);
    assert(!strcmp(last_value, "new"));
    assert(seen_source == CLAW_EXECUTION_MODEL && seen_session == 12 && !strcmp(seen_principal, "agent:9"));
    pthread_mutex_unlock(&result_lock);
    char *before = NULL, *after = NULL;
    assert(claw_event_router_list_rules_json(router, &before) == ESP_OK);
    atomic_store(&fail_rename, 2); // fail installing .new after committed file moved to .bak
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
