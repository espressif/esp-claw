/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "cJSON.h"
#include "claw_lua_module.h"
#include "claw_lua_value.h"
#include "claw_paths.h"
#include "lua_module_http.h"
#include "claw_http_policy.h"
#include "lua_module_web_search.h"
#include "lua_module_storage.h"
#include "lua_module_runtime.h"
#include "lua_module_system.h"
#include "lua_module_time.h"
#include "esp_system.h"
#include "lua_module_llm_inspect.h"
#include "esp_http_client.h"
static const char *roots[CLAW_PATH_ROOT_MAX];
const char *claw_paths_get(claw_path_root_t root)
{
    return roots[root];
}

esp_err_t claw_paths_get_space(claw_path_root_t root, uint64_t *total, uint64_t *available)
{
    (void)root;
    *total = 16ULL * 1024 * 1024 * 1024;
    *available = 15ULL * 1024 * 1024 * 1024;
    return ESP_OK;
}

// Link-time stand-in for claw_restart; its real worker is covered by the claw_utils host tests.
static struct {
    bool pending;
    bool pinned; // Committed restarts cannot be cancelled
    uint32_t delay_ms;
    char reason[32];
} restart_state;
#define HOST_RESTART ((claw_restart_handle_t)&restart_state)
static unsigned format_requests;
static esp_err_t format_result = ESP_OK;

esp_err_t claw_restart_request(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason)
{
    assert(handle == HOST_RESTART);
    if (restart_state.pending) {
        return ESP_ERR_INVALID_STATE;
    }
    restart_state.pending = true;
    restart_state.pinned = false;
    restart_state.delay_ms = delay_ms;
    snprintf(restart_state.reason, sizeof(restart_state.reason), "%s", reason);
    return ESP_OK;
}

esp_err_t claw_restart_request_committed(claw_restart_handle_t handle, uint32_t delay_ms, const char *reason,
                                         claw_restart_commit_fn_t commit, void *ctx)
{
    esp_err_t err = claw_restart_request(handle, delay_ms, reason);
    if (err == ESP_OK) {
        err = commit(ctx);
        restart_state.pending = restart_state.pinned = err == ESP_OK;
    }
    return err;
}

esp_err_t claw_restart_cancel(claw_restart_handle_t handle)
{
    assert(handle == HOST_RESTART);
    if (!restart_state.pending) {
        return ESP_ERR_NOT_FOUND;
    }
    if (restart_state.pinned) {
        return ESP_ERR_INVALID_STATE;
    }
    restart_state.pending = false;
    return ESP_OK;
}

static esp_err_t commit_storage_format(void *ctx)
{
    assert(ctx == &format_requests);
    format_requests += format_result == ESP_OK;
    return format_result;
}

static claw_execution_context_t context = {.source = CLAW_EXECUTION_MODEL, .principal = "business", .session_id = UINT64_MAX};
static char *run_with_timeout(claw_lua_runtime_handle_t runtime, const char *code, const char *path,
                              uint32_t timeout_ms, claw_lua_job_status_t expected)
{
    claw_lua_request_t request = {.code = code, .path = path, .timeout_ms = timeout_ms, .timeout_set = timeout_ms > 0};
    claw_lua_job_id_t id;
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    claw_lua_job_snapshot_t snapshot = {0};
    esp_err_t err = claw_lua_runtime_wait(runtime, id, &context, timeout_ms ? timeout_ms : 5000, &snapshot);
    if (err != ESP_OK || snapshot.status != expected) {
        fprintf(stderr, "business job failed: %s\n", snapshot.json ? snapshot.json : "no snapshot");
    }
    assert(err == ESP_OK && snapshot.status == expected);
    char *json = snapshot.json; snapshot.json = NULL; claw_lua_runtime_snapshot_free(&snapshot);
    return json;
}

static char *run(claw_lua_runtime_handle_t runtime, const char *code, const char *path, claw_lua_job_status_t expected)
{
    return run_with_timeout(runtime, code, path, 0, expected);
}

static void inspection_tests(claw_lua_runtime_handle_t runtime, lua_llm_inspect_handle_t module, llm_inspect_config_t *config)
{
    char *code; assert(asprintf(&code, "return require('llm_inspect').inspect_image({path=[=[%s/image.png]=],prompt='describe'})", roots[CLAW_PATH_DATA]) > 0);
    host_http_pause_inspection(true);
    claw_lua_job_id_t id;
    claw_lua_request_t request = {.code = code};
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    for (unsigned i = 0; i < 5000 && !host_http_inspection_started(); ++i) {
        usleep(1000);
    }
    assert(host_http_inspection_started());
    config->model = "new"; assert(lua_module_llm_inspect_configure(module, config) == ESP_OK);
    char *json = run(runtime, code, NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "busy")); free(json);
    host_http_pause_inspection(false);
    claw_lua_job_snapshot_t result = {0}; assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
    assert(result.status == CLAW_LUA_JOB_DONE && strstr(result.json, "\"value\":\"old\"")); claw_lua_runtime_snapshot_free(&result);
    json = run(runtime, code, NULL, CLAW_LUA_JOB_DONE); assert(strstr(json, "\"value\":\"new\"")); free(json);
    config->model = "nul"; assert(lua_module_llm_inspect_configure(module, config) == ESP_OK);
    json = run(runtime, code, NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "inference_failed")); free(json);
    config->model = "oversized"; assert(lua_module_llm_inspect_configure(module, config) == ESP_OK);
    json = run(runtime, code, NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "inference_failed")); free(json);
    config->model = "new"; config->timeout_ms = 10; assert(lua_module_llm_inspect_configure(module, config) == ESP_OK);
    host_http_pause_inspection(true);
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    for (unsigned i = 0; i < 5000 && !host_http_inspection_started(); ++i) {
        usleep(1000);
    }
    assert(host_http_inspection_started()); usleep(30000); host_http_pause_inspection(false);
    assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
    assert(result.status == CLAW_LUA_JOB_FAILED && strstr(result.json, "inference_failed")); claw_lua_runtime_snapshot_free(&result);
    config->timeout_ms = 1000; assert(lua_module_llm_inspect_configure(module, config) == ESP_OK);
    host_http_pause_inspection(true);
    assert(claw_lua_runtime_submit(runtime, &request, &context, id) == ESP_OK);
    for (unsigned i = 0; i < 5000 && !host_http_inspection_started(); ++i) {
        usleep(1000);
    }
    assert(host_http_inspection_started()); assert(claw_lua_runtime_cancel(runtime, id, &context) == ESP_OK); host_http_pause_inspection(false);
    assert(claw_lua_runtime_wait(runtime, id, &context, 5000, &result) == ESP_OK);
    assert(result.status == CLAW_LUA_JOB_STOPPED); claw_lua_runtime_snapshot_free(&result);
    json = run(runtime, code, NULL, CLAW_LUA_JOB_DONE); free(json);
    json = run(runtime, "return require('llm_inspect').inspect_image({path='/etc/passwd',prompt='describe'})", NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "path_denied")); free(json);
    llm_inspect_config_t empty = {0}; assert(lua_module_llm_inspect_configure(module, &empty) == ESP_OK);
    json = run(runtime, code, NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "not_configured")); free(json);
    assert(!host_http_active()); free(code);
}

static void policy_tests(void)
{
    assert(claw_http_url_allowed("https://ALLOWED.test:443/a?b", "other.test, allowed.test"));
    assert(claw_http_url_allowed("https://a.example.com", "*.example.com"));
    assert(claw_http_url_allowed("https://example.com", "*.example.com"));
    assert(!claw_http_url_allowed("https://badexample.com", "*.example.com"));
    assert(!claw_http_url_allowed("https://example.com.evil", "*.example.com"));
    assert(!claw_http_url_allowed("https://allowed.test@evil.test", "*"));
    assert(!claw_http_url_allowed("https://allowed.test\\@evil.test", "*"));
    assert(!claw_http_url_allowed("https://allowed.test%2fevil", "*"));
    assert(!claw_http_url_allowed("https://allowed.test:65536", "*"));
    assert(!claw_http_url_allowed("https://allowed.test:0", "*"));
    assert(!claw_http_url_allowed("file:///data/file", "*"));
    assert(!claw_http_url_allowed("https://allowed.test\nHost:evil", "*"));
    assert(claw_http_same_origin("https://allowed.test/", "https://ALLOWED.test:443/b"));
    assert(!claw_http_same_origin("http://allowed.test/", "https://allowed.test/"));
    char target[256];
    assert(claw_http_resolve_redirect("https://allowed.test/a/b?q=1", "?v=2", target, sizeof(target)) && !strcmp(target, "https://allowed.test/a/b?v=2"));
    assert(claw_http_resolve_redirect("https://allowed.test/a/b?q=1", "#anchor", target, sizeof(target)) && !strcmp(target, "https://allowed.test/a/b?q=1#anchor"));
    assert(claw_http_resolve_redirect("https://allowed.test/a/b", "c", target, sizeof(target)) && !strcmp(target, "https://allowed.test/a/c"));
    assert(claw_http_resolve_redirect("https://allowed.test", "a", target, sizeof(target)) && !strcmp(target, "https://allowed.test/a"));
    assert(claw_http_resolve_redirect("https://allowed.test/", "//other.test/a", target, sizeof(target)) && !strcmp(target, "https://other.test/a"));
    assert(!claw_http_resolve_redirect("https://allowed.test/", "http://allowed.test/", target, sizeof(target)));
    assert(!claw_http_resolve_redirect("https://allowed.test/", "file:evil", target, sizeof(target)));
}

int main(int argc, char **argv)
{
    assert(argc == 4); setvbuf(stdout, NULL, _IONBF, 0); policy_tests();
    char *data, *system, *results;
    assert(asprintf(&data, "%s/business", argv[1]) > 0); assert(asprintf(&system, "%s/system", argv[1]) > 0);
    assert(asprintf(&results, "%s/results", data) > 0); mkdir(data, 0700); mkdir(system, 0700);
    roots[CLAW_PATH_DATA] = data; roots[CLAW_PATH_SYSTEM] = system;
    claw_hw_registry_handle_t hardware;
    assert(claw_hw_registry_create(&hardware) == ESP_OK);
    const claw_hw_resource_config_t resources[] = {{.resource = "device:test-screen", .policy = CLAW_HW_EXCLUSIVE},
        {.resource = "device:test-bus", .policy = CLAW_HW_SHARED}
    };
    assert(claw_hw_registry_register(hardware, resources, 2) == ESP_OK);
    const char *keys[] = {"device:test-screen", "device:test-bus"};
    const claw_hw_claim_config_t claim = {.owner = "lua/job/1111111111111111", .resources = keys, .resource_count = 2};
    claw_hw_claim_id_t claim_id;
    assert(claw_hw_registry_claim(hardware, &claim, &claim_id) == ESP_OK);
    claw_lua_runtime_config_t config = {.max_jobs = 8, .max_concurrent = 4, .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = 512 * 1024,
                                        .max_result_bytes = 32768, .max_inline_result_bytes = 1024, .log_bytes = 256, .result_storage_bytes = 32768, .result_ttl_seconds = 600,
                                        .default_timeout_ms = 5000, .max_nested_depth = 4, .task_stack_bytes = 16384, .system_root = system, .data_root = data, .results_dir = results
                                       };
    config.hw_registry = hardware;
    claw_service_ref_handle_t time_sync;
    static int time_sync_service;
    assert(claw_service_ref_create(&time_sync) == ESP_OK && claw_service_ref_set(time_sync, &time_sync_service) == ESP_OK);
    const char *providers[] = {"brave", "tavily", "bocha"};
    for (unsigned provider = 0; provider < 3; ++provider) {
        claw_lua_runtime_handle_t runtime; assert(claw_lua_runtime_create(&config, &runtime) == ESP_OK);
        assert(claw_lua_runtime_register_module(runtime, "json", claw_lua_json_open, NULL, NULL) == ESP_OK);
        const lua_module_system_config_t system_config = {.restart = HOST_RESTART};
        assert(lua_module_system_register(runtime, &system_config) == ESP_OK);
        const lua_module_time_config_t time_config = {.time_sync = time_sync};
        assert(lua_module_time_register(runtime, &time_config) == ESP_OK);
        const lua_module_storage_config_t storage_config = {.restart = HOST_RESTART, .commit_format = commit_storage_format, .format_ctx = &format_requests};
        assert(lua_module_runtime_register(runtime) == ESP_OK);
        assert(lua_module_storage_register(runtime, &storage_config) == ESP_OK);
        lua_http_module_handle_t http_module;
        assert(lua_module_http_register(runtime, "allowed.test,other.test,skills-lab.esp-claw.com", &http_module) == ESP_OK);
        lua_module_web_search_config_t search = {.provider = providers[provider], .api_key = "test-key"};
        lua_search_module_handle_t search_module;
        assert(lua_module_web_search_register(runtime, &search, &search_module) == ESP_OK);
        assert(claw_lua_runtime_add_package_path(runtime, data) == ESP_OK);
        lua_llm_inspect_handle_t inspect;
        llm_inspect_config_t inspect_config = {.backend_type = "openai_responses", .model = "old", .base_url = "https://allowed.test/v1", .auth_type = "none", .supports_vision = true};
        assert(lua_module_llm_inspect_register(runtime, &inspect_config, &inspect) == ESP_OK);
        assert(claw_lua_runtime_start(runtime) == ESP_OK);
        char *json = run(runtime, "local r=require('web_search').search({query='test'}); assert(#r==1 and r[1].description=='a\\0b'); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
        json = run(runtime, "return require('web_search').search({query='malformed'})", NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "invalid_response")); free(json);
        unsigned calls = host_http_calls();
        json = run(runtime, "return require('web_search').search({query='provider_redirect'})", NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "provider_error")); free(json);
        assert(host_http_calls() == calls + 1);
        if (!provider) {
            char *development_path;
            assert(asprintf(&development_path, "%s/development.lua", data) > 0);
            json = run(runtime, NULL, development_path, CLAW_LUA_JOB_DONE); free(json); free(development_path);
            json = run(runtime, "local function inner() error('nested failure') end; local function outer() inner(); return 1 end; local result=outer(); return result", NULL, CLAW_LUA_JOB_FAILED);
            assert(strstr(json, "stack traceback:") && strstr(json, "inner") && strstr(json, "outer") && strstr(json, "\"traceback\"")); free(json);
            json = run(runtime, "error(string.rep('错',1000))", NULL, CLAW_LUA_JOB_FAILED);
            cJSON *failed = cJSON_Parse(json); assert(failed);
            const char *failed_id = cJSON_GetStringValue(cJSON_GetObjectItem(failed, "job_id"));
            char *diagnostic_code;
            assert(asprintf(&diagnostic_code, "local d=require('runtime').diagnostics{job_id='%s'}; assert(d.job.error.traceback_truncated); return true", failed_id) > 0);
            cJSON_Delete(failed); free(json);
            json = run(runtime, diagnostic_code, NULL, CLAW_LUA_JOB_DONE); free(json);
            context.session_id = 123;
            char *forbidden_code;
            const char *id_begin = strstr(diagnostic_code, "job_id='") + strlen("job_id='");
            assert(asprintf(&forbidden_code, "local r,e=require('runtime').diagnostics{job_id='%.16s'}; assert(r==nil and e.code=='not_found'); return true", id_begin) > 0);
            json = run(runtime, forbidden_code, NULL, CLAW_LUA_JOB_DONE); free(json);
            context.session_id = UINT64_MAX;
            free(forbidden_code); free(diagnostic_code);
            json = run(runtime, "assert(require('runtime').context().script_path == nil); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            extern void host_advance_time(int64_t);
            host_advance_time(31LL * 24 * 60 * 60 * 1000000);
            // Readings stay integers past the 32-bit millisecond range; elapsed time is wrap-safe.
            json = run(runtime, "local t=require('time'); assert(math.type(t.millis())=='integer'); local t0=t.millis(); local e=t.elapsed_ms(t0); assert(e>=0 and e<1000);"
                       "t.sleep_ms(1); t.sleep_ms(-5); t.sleep_us(10); assert(not pcall(t.sleep_us,1000001)); assert(not pcall(t.sleep_ms,1.5));"
                       "local p=t.periodic(5); assert(p:wait()==true); p:reset(); assert(not pcall(t.periodic,0));"
                       "local c=t.clock(); assert(c.valid and c.time==nil and c.sync.state=='idle');"
                       "assert(t.sync()); assert(t.sync({wait_ms=1000})); assert(not pcall(t.sync,{wait_ms=-1}));"
                       "c=t.clock(); assert(c.sync.attempts==2 and c.sync.last_sync==os.time()); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(claw_service_ref_set(time_sync, NULL) == ESP_OK);
            json = run(runtime, "local t=require('time'); local r,e=t.sync(); assert(r==nil and e.code=='disabled'); assert(t.clock().sync.state=='disabled'); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(claw_service_ref_set(time_sync, &time_sync_service) == ESP_OK);
            json = run(runtime, "local s=require('system'); local info=s.info(); assert(math.type(info.uptime_s)=='integer' and info.uptime_s>=31*24*3600);"
                       "local chip=info.chip; assert(chip.model=='host' and chip.cores==2 and chip.mac=='02:00:00:00:00:01' and chip.flash_size==16777216 and chip.features[1]=='wifi' and chip.features[2]=='ble');"
                       "local f=info.firmware; assert(f.version=='host version' and f.git=='host revision' and f.app_name=='host_app' and f.idf);"
                       "assert(info.reset_reason=='software');"
                       "local m=s.memory(); assert(m.internal.free==7000000 and m.internal.total==8000000 and m.internal.largest_block==5000000 and m.psram and m.default==nil);"
                       "local tasks=s.tasks(); assert(#tasks==2 and tasks[1].name=='IDLE0' and tasks[2].state=='running' and tasks[1].stack_free_bytes>0);"
                       "assert(s.cpu==nil and s.snapshot==nil and s.millis==nil and s.clock==nil);"
                       "local n=s.netifs(); assert(#n==1 and n[1].key=='WIFI_STA_DEF' and n[1].up and n[1].ipv4.address=='127.0.0.1' and n[1].mac=='02:02:02:02:02:02');"
                       "local w=s.wifi(); assert(w.connected and w.ssid=='host wifi' and w.rssi==-30 and w.auth_mode=='wpa2_psk');"
                       "require('json').encode(info); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            json = run(runtime, "assert(require('system').restart()); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(restart_state.pending && restart_state.delay_ms == 500 && !strcmp(restart_state.reason, "lua"));
            json = run(runtime, "local s=require('system'); local r,e=s.restart({delay_ms=10}); assert(r==nil and e.code=='busy');"
                       "assert(s.cancel_restart()); r,e=s.cancel_restart(); assert(r==nil and e.code=='not_pending');"
                       "assert(s.restart({delay_ms=0,reason='update'})); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(restart_state.pending && restart_state.delay_ms == 0 && !strcmp(restart_state.reason, "update"));
            json = run(runtime, "local r,e=require('storage').format_data(); assert(r==nil and e.code=='busy'); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(format_requests == 0);
            restart_state.pending = false;
            json = run(runtime, "assert(require('storage').format_data()); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(format_requests == 1 && restart_state.pending && restart_state.pinned && restart_state.delay_ms == 500);
            json = run(runtime, "local r,e=require('system').cancel_restart(); assert(r==nil and e.code=='busy'); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(restart_state.pending);
            restart_state.pending = restart_state.pinned = false; format_result = ESP_FAIL;
            json = run(runtime, "local r,e=require('storage').format_data(); assert(r==nil and e.code=='format_failed'); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            assert(format_requests == 1 && !restart_state.pending); format_result = ESP_OK;
            json = run(runtime, "return require('system').restart({delay_ms=-1})", NULL, CLAW_LUA_JOB_FAILED); free(json);
            json = run(runtime, "return require('system').restart({reason=''})", NULL, CLAW_LUA_JOB_FAILED); free(json);
            assert(!restart_state.pending);
            inspection_tests(runtime, inspect, &inspect_config);
            char *installer; assert(asprintf(&installer, "%s/installer.lua", data) > 0);
            FILE *in = fopen(argv[3], "rb"),*out = fopen(installer, "wb"); assert(in && out);
            int byte; while ((byte = fgetc(in)) != EOF) fputc(byte, out); fclose(in); fclose(out); free(installer);
            json = run(runtime, "args={action='fetch_metadata',kind='app',id='fixture'}; return (require('installer'))", NULL, CLAW_LUA_JOB_DONE); assert(strstr(json, "launcher.json")); free(json);
            json = run(runtime, "args={action='install',kind='app',id='fixture',files={'launcher.json','scripts/main.lua','icon.bin'}}; local r=require('installer'); assert(r.publication_required); local s=require('storage'); local f <close> = assert(io.open(s.get_root_dir()..'/apps/fixture/scripts/main.lua')); assert(f:read('a')=='return true'); return r", NULL, CLAW_LUA_JOB_DONE); free(json);
            unsigned calls_before = host_http_calls();
            json = run(runtime, "args={action='install',kind='app',id='fixture',files={'launcher.json','../bad'}}; return (require('installer'))", NULL, CLAW_LUA_JOB_FAILED); free(json); assert(host_http_calls() == calls_before);
            json = run(runtime, "return require('web_search').search({query='LONGQUERY'..string.rep('x',1000)})", NULL, CLAW_LUA_JOB_DONE); free(json);
            // Execute the checked-in script from an allowed path.
            FILE *src = fopen(argv[2], "rb"); assert(src); char *path; assert(asprintf(&path, "%s/business_tests.lua", data) > 0);
            FILE *dst = fopen(path, "wb"); assert(dst); int ch; while ((ch = fgetc(src)) != EOF) fputc(ch, dst); fclose(src); fclose(dst);
            json = run(runtime, NULL, path, CLAW_LUA_JOB_DONE); free(json); free(path);
            json = run_with_timeout(runtime,
                                    "local s=require('storage'); local p=s.join_path(s.get_root_dir(),'slow.bin');"
                                    "local r,e=require('http').request{url='https://allowed.test/slow-file',output_path=p,"
                                    " timeout_ms=160000,io_timeout_ms=20000}; assert(r,e and e.message);"
                                    "local f <close> = assert(io.open(p,'rb')); assert(r.bytes==13 and f:read('a')==string.rep('x',13)); return true",
                                    NULL, 180000, CLAW_LUA_JOB_DONE);
            free(json);
            for (unsigned attempt = 0; attempt < 20; ++attempt) {
                json = run(runtime, "local held={}; for i=1,16 do held[i]=string.rep('z',25000) end; local ok,r=pcall(require('http').request,{url='https://allowed.test/large',max_bytes=70000}); assert(#held==16); assert(not ok or r==nil); return true", NULL, CLAW_LUA_JOB_DONE); free(json);
            }
            // A large result survives its originating VM, is scoped, and cannot be overwritten.
            json = run(runtime, "return string.rep('r',8000)", NULL, CLAW_LUA_JOB_DONE);
            cJSON *snapshot = cJSON_Parse(json); assert(snapshot); const cJSON *ref = cJSON_GetObjectItem(snapshot, "result_ref");
            const char *result_path = cJSON_GetStringValue(cJSON_GetObjectItem(ref, "path")); assert(result_path);
            char *code; assert(asprintf(&code, "local p=[=[%s]=]; local f <close> = assert(io.open(p)); assert(#f:read('a')==8002); assert(not io.open(p,'w')); return true", result_path) > 0);
            char *answer = run(runtime, code, NULL, CLAW_LUA_JOB_DONE); free(answer); free(code);
            context.session_id = 2;
            assert(asprintf(&code, "return assert(io.open([=[%s]=])):read('a')", result_path) > 0);
            answer = run(runtime, code, NULL, CLAW_LUA_JOB_FAILED); free(answer); free(code); context.session_id = UINT64_MAX;
            cJSON_Delete(snapshot); free(json);
        }
        assert(lua_module_http_configure(http_module, "other.test") == ESP_OK);
        json = run(runtime, "return require('http').request({url='https://allowed.test/ok'})", NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "host_denied")); free(json);
        assert(lua_module_http_configure(http_module, "allowed.test,other.test,skills-lab.esp-claw.com") == ESP_OK);
        search.api_key = ""; assert(lua_module_web_search_configure(search_module, &search) == ESP_OK);
        json = run(runtime, "return require('web_search').search({query='test'})", NULL, CLAW_LUA_JOB_FAILED); assert(strstr(json, "not_configured")); free(json);
        search.api_key = "rotated-key"; assert(lua_module_web_search_configure(search_module, &search) == ESP_OK);
        json = run(runtime, "return require('web_search').search({query='test'})", NULL, CLAW_LUA_JOB_DONE); free(json);
        assert(!host_http_active());
        assert(claw_lua_runtime_stop(runtime, 5000) == ESP_OK); assert(claw_lua_runtime_delete(runtime) == ESP_OK);
        printf("business module tests passed: %s\n", providers[provider]);
    }
    assert(claw_service_ref_delete(time_sync) == ESP_OK);
    assert(claw_hw_registry_release(hardware, claim_id) == ESP_OK);
    assert(claw_hw_registry_unregister(hardware, keys, 2) == ESP_OK);
    assert(claw_hw_registry_delete(hardware) == ESP_OK);
    free(data); free(system); free(results); return 0;
}
