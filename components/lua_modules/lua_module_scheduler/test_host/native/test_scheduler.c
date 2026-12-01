/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "claw_scheduler_internal.h"
#include "lua_module_scheduler.h"
#include "claw_lua_value.h"

extern atomic_bool host_nvs_fail_commit;
void host_nvs_clear(void);
void host_nvs_corrupt(void);
static atomic_int_fast64_t now_ms = INT64_C(1794538123000);
static atomic_uint publications;
static atomic_bool block_publish, entered_publish;
static atomic_int publish_result;
static claw_scheduler_handle_t active_service;
static claw_scheduler_snapshot_t snapshot;
static const char *mount_root;
static char pending_id[48];
static bool complete_inline;

int __real_mkdir(const char *path, mode_t mode);
int __wrap_mkdir(const char *path, mode_t mode)
{
    if (mount_root && !strcmp(path, mount_root)) {
        errno = EINVAL; // Match ESP-IDF FATFS at the mounted root.
        return -1;
    }
    return __real_mkdir(path, mode);
}

int gettimeofday(struct timeval *out, void *zone)
{
    (void)zone;
    int64_t value = atomic_load(&now_ms); out->tv_sec = value / 1000; out->tv_usec = (value % 1000) * 1000; return 0;
}

static esp_err_t publish(const claw_event_t *event, void *ctx)
{
    assert(ctx == &publications);
    strcpy(pending_id, event->event_id);
    if (complete_inline) {
        assert(claw_scheduler_complete_event(active_service, event->event_id, ESP_OK) == ESP_OK);
    }
    cJSON *payload = cJSON_Parse(event->payload_json); assert(payload);
    cJSON *id = cJSON_GetObjectItemCaseSensitive(payload, "schedule_id"); assert(cJSON_IsString(id));
    assert(cJSON_IsString(cJSON_GetObjectItemCaseSensitive(payload, "planned_time_ms")));
    assert(claw_scheduler_get_snapshot(active_service, id->valuestring, &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_SCHEDULER_STATUS_RUNNING);
    assert(claw_scheduler_pause(active_service, id->valuestring) == ESP_ERR_INVALID_STATE);
    assert(claw_scheduler_reload(active_service) == ESP_ERR_INVALID_STATE);
    atomic_fetch_add(&publications, 1); atomic_store(&entered_publish, true);
    while (atomic_load(&block_publish)) {
        usleep(1000);
    }
    cJSON_Delete(payload);
    return atomic_load(&publish_result);
}

static void put_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb"); assert(f); assert(fwrite(text, 1, strlen(text), f) == strlen(text)); assert(!fclose(f));
}

static void wait_publications(unsigned wanted)
{
    for (unsigned i = 0; i < 3000 && atomic_load(&publications) < wanted; ++i) {
        usleep(1000);
    }
    assert(atomic_load(&publications) == wanted);
}

static void lua_run(claw_lua_runtime_handle_t runtime, const char *code, bool ok)
{
    claw_lua_request_t request = {.code = code};
    claw_execution_context_t context = {.source = CLAW_EXECUTION_SERVICE, .principal = "scheduler-test"};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    claw_lua_job_snapshot_t job;
    assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &job) == ESP_OK);
    if ((job.status == CLAW_LUA_JOB_DONE) != ok) {
        fprintf(stderr, "Unexpected Lua result: %s\n", job.json);
    }
    assert((job.status == CLAW_LUA_JOB_DONE) == ok);
    claw_lua_runtime_snapshot_free(&job);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    mount_root = argv[1];
    char *path = NULL,*system = NULL,*data = NULL,*results = NULL,*backup = NULL,*corrupt = NULL;
    assert(asprintf(&path, "%s/schedules.json", argv[1]) > 0);
    assert(asprintf(&backup, "%s.bak", path) > 0);
    assert(asprintf(&corrupt, "%s.corrupt", path) > 0);
    assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&data, "%s/data", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0);
    assert(!mkdir(system, 0700)); assert(!mkdir(data, 0700));
    claw_scheduler_config_t config = CLAW_SCHEDULER_DEFAULT_CONFIG();
    config.schedules_path = path; config.tick_ms = 10; config.publish_event = publish; config.publish_ctx = &publications; config.persist_after_fire = true;
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    claw_scheduler_item_t *item = calloc(1, sizeof(*item)); assert(item);
    assert(claw_scheduler_parse_item_json_string("{\"id\":\"fast\",\"kind\":\"interval\",\"interval_ms\":1,\"start_at_ms\":\"1\"}", item) == ESP_OK);
    int64_t next = 0;
    assert(claw_scheduler_compute_next_fire(item, INT64_C(1794538123000), 0, &next) == ESP_OK && next == INT64_C(1794538123001));
    assert(!setenv("TZ", "UTC0", 1)); tzset();
    const struct {
        const char *expr;
        int64_t next_ms;
    } cron_cases[] = { // Anchor: Saturday 2026-12-05 12:00 UTC.
        {"30 8 * * 1-5", INT64_C(1796632200000)},        // Monday 08:30
        {"0,30 9-17/4 * * *", INT64_C(1796475600000)},   // Same day 13:00
        {"5-59/20 * * * *", INT64_C(1796472300000)},     // Same day 12:05
        {"0 0 * * 7", INT64_C(1796515200000)},           // Sunday alias
        {"0 0 1,15 * 5", INT64_C(1796947200000)},        // Friday 12-11 matches before the 15th
        {"0 0 1,15 * *", INT64_C(1797292800000)},        // 15th when weekday is unrestricted
        {"0 9 * jan,JUL Mon-Fri", INT64_C(1798794000000)}, // Friday 2027-01-01 09:00
        {"0 0 30 2 mon", INT64_C(1801440000000)},        // Feb 30 is unreachable, but February Mondays match
        {"@daily", INT64_C(1796515200000)},
        {" @HOURLY ", INT64_C(1796475600000)},
        {"0 0 29 2 *", INT64_C(1835395200000)},          // Next leap day is more than a year away
    };
    for (size_t i = 0; i < sizeof(cron_cases) / sizeof(cron_cases[0]); ++i) {
        char json[128];
        snprintf(json, sizeof(json), "{\"id\":\"cron\",\"kind\":\"cron\",\"cron_expr\":\"%s\"}", cron_cases[i].expr);
        assert(claw_scheduler_parse_item_json_string(json, item) == ESP_OK);
        assert(claw_scheduler_compute_next_fire(item, INT64_C(1796472000000), 0, &next) == ESP_OK && next == cron_cases[i].next_ms);
    }
    const char *bad[] = {
        "{\"id\":\"bad\",\"id\":\"duplicate\",\"kind\":\"interval\",\"interval_ms\":1}",
        "{\"id\":\"bad\\u0000hidden\",\"kind\":\"interval\",\"interval_ms\":1}",
        "{\"id\":\"bad\",\"kind\":\"unknown\"}",
        "{\"id\":\"bad\",\"kind\":\"interval\",\"interval_ms\":1e99}",
        "{\"id\":\"bad\",\"kind\":\"interval\",\"interval_ms\":1.2}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"*/1x * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"999999999999999999999 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"5-1 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"1-2-3 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"1,,2 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"*/0 * * * *\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"0 0 * * 8\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"0 0 * * monday\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"0 0 * * mon-sun\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"@reboot\"}",
        "{\"id\":\"bad\",\"kind\":\"cron\",\"cron_expr\":\"@daily *\"}",
        "{\"id\":\"bad\",\"kind\":\"interval\",\"interval_ms\":1,\"payload_json\":\"{bad}\"}",
        "{\"id\":\"bad\",\"kind\":\"once\",\"start_at_ms\":\"9223372036854775807\"}",
        "{\"id\":\"bad\",\"kind\":\"once\",\"start_at_ms\":100,\"end_at_ms\":10}"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        assert(claw_scheduler_parse_item_json_string(bad[i], item) != ESP_OK);
    }
    // Unreachable dates are rejected on add, but definitions saved by older firmware still load.
    assert(claw_scheduler_parse_item_json_string("{\"id\":\"never\",\"kind\":\"cron\",\"cron_expr\":\"0 0 31 4,6,9,11 *\"}", item) == ESP_OK);
    assert(claw_scheduler_compute_next_fire(item, INT64_C(1796472000000), 0, &next) == ESP_FAIL);
    assert(claw_scheduler_add(active_service, item) == ESP_ERR_INVALID_ARG);
    assert(claw_scheduler_parse_item_json_string("{\"id\":\"once\",\"kind\":\"once\",\"start_at_ms\":\"1794538133000\"}", item) == ESP_OK);
    assert(claw_scheduler_add(active_service, item) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "once", &snapshot) == ESP_OK && snapshot.next_fire_ms == -1);
    assert(claw_scheduler_handle_time_sync(active_service) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "once", &snapshot) == ESP_OK && snapshot.next_fire_ms == INT64_C(1794538133000));
    assert(claw_scheduler_pause(active_service, "once") == ESP_OK);
    assert(claw_scheduler_resume(active_service, "once") == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "once", &snapshot) == ESP_OK && snapshot.status == CLAW_SCHEDULER_STATUS_SCHEDULED);
    atomic_store(&host_nvs_fail_commit, true);
    assert(claw_scheduler_pause(active_service, "once") == ESP_FAIL);
    assert(claw_scheduler_get_snapshot(active_service, "once", &snapshot) == ESP_OK && snapshot.status == CLAW_SCHEDULER_STATUS_SCHEDULED);
    assert(claw_scheduler_enable(active_service, "once", false) == ESP_OK); // Durable definition is authoritative.
    atomic_store(&host_nvs_fail_commit, false);
    assert(claw_scheduler_enable(active_service, "once", true) == ESP_OK);
    assert(claw_scheduler_trigger_now(active_service, "once") == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "once", &snapshot) == ESP_OK && snapshot.run_count == 1 && snapshot.next_fire_ms == -1);
    assert(claw_scheduler_reload(active_service) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "once", &snapshot) == ESP_OK && snapshot.next_fire_ms == -1);
    assert(claw_scheduler_remove(active_service, "once") == ESP_OK);
    assert(claw_scheduler_parse_item_json_string("{\"id\":\"tick\",\"kind\":\"interval\",\"interval_ms\":100}", item) == ESP_OK);
    assert(claw_scheduler_add(active_service, item) == ESP_OK);
    assert(claw_scheduler_pause(active_service, "tick") == ESP_OK);
    assert(claw_scheduler_trigger_now(active_service, "tick") == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "tick", &snapshot) == ESP_OK && snapshot.status == CLAW_SCHEDULER_STATUS_PAUSED);
    assert(claw_scheduler_resume(active_service, "tick") == ESP_OK);
    assert(claw_scheduler_start(active_service) == ESP_OK);
    unsigned before = atomic_load(&publications);
    atomic_store(&block_publish, true); atomic_store(&entered_publish, false); atomic_fetch_add(&now_ms, 100);
    wait_publications(before + 1);
    assert(claw_scheduler_stop(active_service, 0) == ESP_ERR_TIMEOUT);
    assert(claw_scheduler_delete(active_service) == ESP_ERR_INVALID_STATE);
    atomic_store(&block_publish, false);
    assert(claw_scheduler_stop(active_service, 2000) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "tick", &snapshot) == ESP_OK && snapshot.run_count == 2);
    assert(claw_scheduler_start(active_service) == ESP_OK);
    atomic_store(&publish_result, ESP_FAIL); atomic_fetch_add(&now_ms, 100); wait_publications(before + 2);
    usleep(30000);
    assert(claw_scheduler_get_snapshot(active_service, "tick", &snapshot) == ESP_OK && snapshot.status == CLAW_SCHEDULER_STATUS_ERROR);
    assert(claw_scheduler_reload(active_service) == ESP_OK);
    assert(claw_scheduler_handle_time_sync(active_service) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "tick", &snapshot) == ESP_OK && snapshot.status == CLAW_SCHEDULER_STATUS_ERROR);
    atomic_fetch_add(&now_ms, 500); usleep(30000); assert(atomic_load(&publications) == before + 2);
    atomic_store(&publish_result, ESP_OK);
    assert(claw_scheduler_resume(active_service, "tick") == ESP_OK);
    atomic_fetch_add(&now_ms, 1000); usleep(30000);
    assert(claw_scheduler_get_snapshot(active_service, "tick", &snapshot) == ESP_OK && snapshot.missed_count == 1);
    assert(claw_scheduler_stop(active_service, 2000) == ESP_OK);
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "tick", &snapshot) == ESP_OK && snapshot.run_count == 2);
    assert(claw_scheduler_remove(active_service, "tick") == ESP_OK);
    // Real module + VM: exact millisecond strings, receipts, no 8 KiB list truncation, and table validation.
    claw_lua_runtime_handle_t runtime;
    claw_lua_runtime_config_t runtime_config = {.system_root = system, .data_root = data, .results_dir = results,
                                                .max_jobs = 8, .max_concurrent = 2, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 1024 * 1024,
                                                .max_result_bytes = 32768, .max_inline_result_bytes = 1024, .log_bytes = 256, .result_storage_bytes = 65536,
                                                .result_ttl_seconds = 600, .default_timeout_ms = 5000, .max_nested_depth = 4, .task_stack_bytes = 16384
                                               };
    assert(claw_lua_runtime_create(&runtime_config, &runtime) == ESP_OK);
    claw_service_ref_handle_t scheduler_reference;
    assert(claw_service_ref_create(&scheduler_reference) == ESP_OK);
    assert(claw_service_ref_set(scheduler_reference, active_service) == ESP_OK);
    assert(lua_module_scheduler_register(runtime, scheduler_reference) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    lua_run(runtime, "local s=require('scheduler'); for i=1,24 do assert(s.add({id='lua'..i,kind='interval',interval_ms=60000,text=string.rep('x',200)})) end; local list=assert(s.list()); assert(#list==24); assert(list[1].interval_ms=='60000'); assert(#list[24].text==200); assert(s.pause('lua1')); assert(s.resume('lua1')); assert(s.get('lua1').status=='scheduled'); return true", true);
    char *json = NULL; assert(claw_scheduler_list_json(active_service, &json) == ESP_OK && strlen(json) > 8192); free(json);
    lua_run(runtime, "local s=require('scheduler'); local x,e=s.add({id=string.rep('x',64),kind='interval',interval_ms=1}); assert(x==nil and e.code=='too_large'); x,e=s.add({id='bad',kind='interval',interval_ms=1,text=string.rep('x',256)}); assert(x==nil and e.code=='too_large'); x,e=s.add({id='nul',kind='interval',interval_ms=1,text='a\\0b'}); assert(x==nil and e.code=='invalid_schedule'); return true", true);
    lua_run(runtime, "return require('scheduler').get('bad\\0suffix')", false);
    lua_run(runtime, "local s=require('scheduler'); assert(s.add({id='future',kind='once',start_at_ms='1893456000001'})); assert(s.get('future').start_at_ms=='1893456000001'); assert(s.enable('future',false)); assert(not s.get('future').enabled); return true", true);
    assert(claw_lua_runtime_stop(runtime, 3000) == ESP_OK); assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(claw_service_ref_quiesce(scheduler_reference, 0) == ESP_OK);
    assert(claw_service_ref_set(scheduler_reference, NULL) == ESP_OK);
    runtime_config.max_vm_bytes = 24000;
    assert(claw_lua_runtime_create(&runtime_config, &runtime) == ESP_OK);
    assert(lua_module_scheduler_register(runtime, scheduler_reference) == ESP_OK);
    assert(claw_lua_runtime_start(runtime) == ESP_OK);
    lua_run(runtime, "local r,e=require('scheduler').list(); assert(r==nil and e.code=='unavailable'); return true", true);
    assert(claw_service_ref_set(scheduler_reference, active_service) == ESP_OK);
    lua_run(runtime, "return require('scheduler').list()", false); // Owned native JSON must be released on Lua OOM.
    assert(claw_lua_runtime_stop(runtime, 3000) == ESP_OK); assert(claw_lua_runtime_delete(runtime) == ESP_OK);
    assert(claw_service_ref_delete(scheduler_reference) == ESP_OK);
    // Malformed reload preserves the current snapshot. A failed definition write rolls back RAM.
    put_file(path, "[{\"id\":\"bad\",\"kind\":\"unknown\"}]"); assert(claw_scheduler_reload(active_service) != ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "lua1", &snapshot) == ESP_OK);
    assert(!unlink(path)); assert(!mkdir(path, 0700));
    assert(claw_scheduler_remove(active_service, "lua1") != ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "lua1", &snapshot) == ESP_OK);
    assert(!rmdir(path));
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    put_file(backup, "[{\"id\":\"recovered\",\"kind\":\"interval\",\"interval_ms\":1000}]");
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    assert(access(path, F_OK) == 0 && access(backup, F_OK) != 0);
    assert(claw_scheduler_get_snapshot(active_service, "recovered", &snapshot) == ESP_OK);
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    // Startup discards unreadable runtime state and sets unusable definitions aside.
    claw_scheduler_entry_t probe = {0};
    host_nvs_corrupt();
    assert(claw_scheduler_load_state(path, &probe, 1) == ESP_ERR_INVALID_ARG);
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    assert(claw_scheduler_load_state(path, &probe, 1) == ESP_ERR_NOT_FOUND);
    assert(claw_scheduler_get_snapshot(active_service, "recovered", &snapshot) == ESP_OK && snapshot.run_count == 0);
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    put_file(path, "[broken");
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    assert(claw_scheduler_list_json(active_service, &json) == ESP_OK && !strcmp(json, "[]")); free(json);
    assert(access(path, F_OK) != 0 && !unlink(corrupt));
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    host_nvs_clear();
    config.await_completion = true;
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    assert(claw_scheduler_parse_item_json_string("{\"id\":\"receipt\",\"kind\":\"once\",\"start_at_ms\":\"1893456000001\"}", item) == ESP_OK);
    assert(claw_scheduler_add(active_service, item) == ESP_OK);
    atomic_store(&publish_result, ESP_OK);
    assert(claw_scheduler_trigger_now(active_service, "receipt") == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "receipt", &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_SCHEDULER_STATUS_RUNNING && snapshot.run_count == 0);
    assert(claw_scheduler_remove(active_service, "receipt") == ESP_ERR_INVALID_STATE);
    // Recreate after a checkpointed accepted operation: uncertainty must not
    // become scheduled work or a false success after restart.
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    assert(claw_scheduler_create(&config, &active_service) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "receipt", &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_SCHEDULER_STATUS_ERROR && snapshot.run_count == 0);
    assert(claw_scheduler_complete_event(active_service, pending_id, ESP_OK) == ESP_ERR_NOT_FOUND);
    assert(claw_scheduler_trigger_now(active_service, "receipt") == ESP_OK);
    assert(claw_scheduler_complete_event(active_service, pending_id, ESP_FAIL) == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "receipt", &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_SCHEDULER_STATUS_ERROR && snapshot.run_count == 0);
    assert(claw_scheduler_complete_event(active_service, pending_id, ESP_OK) == ESP_ERR_NOT_FOUND);
    complete_inline = true;
    assert(claw_scheduler_trigger_now(active_service, "receipt") == ESP_OK);
    assert(claw_scheduler_get_snapshot(active_service, "receipt", &snapshot) == ESP_OK);
    assert(snapshot.status == CLAW_SCHEDULER_STATUS_COMPLETED && snapshot.run_count == 1);
    assert(claw_scheduler_delete(active_service) == ESP_OK);
    host_nvs_clear(); free(path); free(backup); free(corrupt); free(system); free(data); free(results); free(item);
    puts("Scheduler lifecycle, concurrency, precision, persistence and real Lua integration passed");
    return 0;
}
