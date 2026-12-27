/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_lua_runtime.h"
#include "claw_service_ref.h"
#include "claw_test_runner.h"
#include "lua_module_scheduler.h"
#include "scheduler_test.h"
#include "unity.h"

// Every add rewrites the definitions file, which takes most of a second on chip flash.
#define LUA_JOB_TIMEOUT_MS  60000
#define LUA_VM_BYTES        (1024 * 1024)
// Large enough to load the module, too small to copy a long schedule list.
#define LUA_TIGHT_VM_BYTES  24000
#define LIST_TRUNCATION     8192
#define ITEM_JSON_BYTES     320

// Teardown stops the runtime and releases the reference even when a case fails.
static claw_lua_runtime_handle_t start_runtime(size_t vm_bytes)
{
    const char *root = claw_test_runner_root();
    const claw_lua_runtime_config_t config = {
        .system_root = root, .data_root = root, .results_dir = g_scheduler_test.results, .max_jobs = 8, .max_concurrent = 2,
        .max_script_bytes = 65536, .max_args_bytes = 65536, .max_vm_bytes = vm_bytes, .max_result_bytes = 32768,
        .max_inline_result_bytes = 1024, .log_bytes = 256, .result_storage_bytes = 65536, .result_ttl_seconds = 600,
        .default_timeout_ms = LUA_JOB_TIMEOUT_MS, .max_nested_depth = 4, .task_stack_bytes = 16384,
    };
    if (!g_scheduler_test.reference) {
        TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_create(&g_scheduler_test.reference));
    }
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_create(&config, &g_scheduler_test.runtime));
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_scheduler_register(g_scheduler_test.runtime, g_scheduler_test.reference));
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_start(g_scheduler_test.runtime));
    return g_scheduler_test.runtime;
}

static void lua_run(claw_lua_runtime_handle_t runtime, const char *code, bool ok)
{
    claw_lua_request_t request = {.code = code};
    const claw_execution_context_t context = {.source = CLAW_EXECUTION_SERVICE, .principal = "scheduler-test"};
    claw_lua_job_id_t id;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(runtime, &request, &context, id));
    claw_lua_job_snapshot_t job;
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(runtime, CLAW_LUA_JOB_BY_ID, id, &context, LUA_JOB_TIMEOUT_MS, &job));
    bool done = job.status == CLAW_LUA_JOB_DONE;
    if (done != ok) {
        printf("unexpected Lua result: %s\n", job.json ? job.json : "(none)");
    }
    claw_lua_runtime_snapshot_free(&job);
    TEST_ASSERT_EQUAL(ok, done);
}

TEST_CASE("Lua bindings keep millisecond strings exact and validate tables", "[scheduler][lua]")
{
    scheduler_test_create();
    claw_lua_runtime_handle_t runtime = start_runtime(LUA_VM_BYTES);
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(g_scheduler_test.reference, g_scheduler_test.service));
    lua_run(runtime, "local s=require('scheduler'); for i=1,24 do assert(s.add({id='lua'..i,kind='interval',interval_ms=60000,"
            "text=string.rep('x',200)})) end; local list=assert(s.list()); assert(#list==24); assert(list[1].interval_ms=='60000'); "
            "assert(#list[24].text==200); assert(s.pause('lua1')); assert(s.resume('lua1')); "
            "assert(s.get('lua1').status=='scheduled'); return true", true);
    char *json = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_list_json(g_scheduler_test.service, &json));
    size_t length = strlen(json);
    free(json);
    TEST_ASSERT_GREATER_THAN_UINT(LIST_TRUNCATION, length);
    lua_run(runtime, "local s=require('scheduler'); local x,e=s.add({id=string.rep('x',64),kind='interval',interval_ms=1}); "
            "assert(x==nil and e.code=='too_large'); x,e=s.add({id='bad',kind='interval',interval_ms=1,text=string.rep('x',256)}); "
            "assert(x==nil and e.code=='too_large'); x,e=s.add({id='nul',kind='interval',interval_ms=1,text='a\\0b'}); "
            "assert(x==nil and e.code=='invalid_schedule'); return true", true);
    lua_run(runtime, "return require('scheduler').get('bad\\0suffix')", false);
    lua_run(runtime, "local s=require('scheduler'); assert(s.add({id='future',kind='once',start_at_ms='1893456000001'})); "
            "assert(s.get('future').start_at_ms=='1893456000001'); assert(s.enable('future',false)); "
            "assert(not s.get('future').enabled); return true", true);
}

TEST_CASE("Lua bindings report a missing service and release native JSON on VM OOM", "[scheduler][lua]")
{
    scheduler_test_create();
    claw_scheduler_item_t *item = calloc(1, sizeof(*item));
    TEST_ASSERT_NOT_NULL(item);
    // The list must not fit in the tight VM.
    for (int i = 0; i < 24; ++i) {
        char json[ITEM_JSON_BYTES];
        snprintf(json, sizeof(json), "{\"id\":\"oom%d\",\"kind\":\"interval\",\"interval_ms\":60000,\"text\":\"%0200d\"}", i, 0);
        scheduler_test_parse(json, item);
        TEST_ASSERT_EQUAL(ESP_OK, claw_scheduler_add(g_scheduler_test.service, item));
    }
    free(item);
    claw_lua_runtime_handle_t runtime = start_runtime(LUA_TIGHT_VM_BYTES);
    lua_run(runtime, "local r,e=require('scheduler').list(); assert(r==nil and e.code=='unavailable'); return true", true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(g_scheduler_test.reference, g_scheduler_test.service));
    lua_run(runtime, "return require('scheduler').list()", false);
}
