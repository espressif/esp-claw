/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>
#include <string.h>

#include "claw_http_policy.h"
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_http.h"
#include "lua_module_json.h"
#include "lua_module_runtime.h"
#include "lua_module_storage.h"
#include "mock_http_client.h"
#include "unity.h"

#define HTTP_TEST_ALLOWLIST "allowed.test,other.test,skills-lab.esp-claw.com"

CLAW_TEST_LUA_EMBEDDED(http_contract_lua);
CLAW_TEST_LUA_EMBEDDED(download_package_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("http_contract.lua", http_contract_lua),
    CLAW_TEST_LUA_SCRIPT("installer.lua", download_package_lua),
};

static lua_http_module_handle_t s_http_module;

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_json_register(runtime);
    if (err == ESP_OK) {
        err = lua_module_runtime_register(runtime);
    }
    if (err == ESP_OK) {
        err = lua_module_storage_register(runtime, NULL);
    }
    if (err == ESP_OK) {
        err = lua_module_http_register(runtime, HTTP_TEST_ALLOWLIST, &s_http_module);
    }
    if (err == ESP_OK) {
        char lua_dir[256];
        TEST_ASSERT(snprintf(lua_dir, sizeof(lua_dir), "%s/lua", claw_test_runner_root()) < (int)sizeof(lua_dir));
        err = claw_lua_runtime_add_package_path(runtime, lua_dir);
    }
    return err;
}

void claw_test_case_setup(void)
{
    s_http_module = NULL;
    mock_http_reset();
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    s_http_module = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
}

static void start_lua_fixture(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install,
    };
    claw_test_lua_begin(&config);
    TEST_ASSERT_NOT_NULL(s_http_module);
}

TEST_CASE("http policy enforces allowlist, same-origin and redirect rules", "[http]")
{
    TEST_ASSERT_TRUE(claw_http_url_allowed("https://ALLOWED.test:443/a?b", "other.test, allowed.test"));
    TEST_ASSERT_TRUE(claw_http_url_allowed("https://a.example.com", "*.example.com"));
    TEST_ASSERT_TRUE(claw_http_url_allowed("https://example.com", "*.example.com"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://badexample.com", "*.example.com"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://example.com.evil", "*.example.com"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://allowed.test@evil.test", "*"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://allowed.test\\@evil.test", "*"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://allowed.test%2fevil", "*"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://allowed.test:65536", "*"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://allowed.test:0", "*"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("file:///data/file", "*"));
    TEST_ASSERT_FALSE(claw_http_url_allowed("https://allowed.test\nHost:evil", "*"));
    TEST_ASSERT_TRUE(claw_http_same_origin("https://allowed.test/", "https://ALLOWED.test:443/b"));
    TEST_ASSERT_FALSE(claw_http_same_origin("http://allowed.test/", "https://allowed.test/"));

    char target[256];
    TEST_ASSERT_TRUE(claw_http_resolve_redirect("https://allowed.test/a/b?q=1", "?v=2", target, sizeof(target)));
    TEST_ASSERT_EQUAL_STRING("https://allowed.test/a/b?v=2", target);
    TEST_ASSERT_TRUE(claw_http_resolve_redirect("https://allowed.test/a/b?q=1", "#anchor", target, sizeof(target)));
    TEST_ASSERT_EQUAL_STRING("https://allowed.test/a/b?q=1#anchor", target);
    TEST_ASSERT_TRUE(claw_http_resolve_redirect("https://allowed.test/a/b", "c", target, sizeof(target)));
    TEST_ASSERT_EQUAL_STRING("https://allowed.test/a/c", target);
    TEST_ASSERT_TRUE(claw_http_resolve_redirect("https://allowed.test", "a", target, sizeof(target)));
    TEST_ASSERT_EQUAL_STRING("https://allowed.test/a", target);
    TEST_ASSERT_TRUE(claw_http_resolve_redirect("https://allowed.test/", "//other.test/a", target, sizeof(target)));
    TEST_ASSERT_EQUAL_STRING("https://other.test/a", target);
    TEST_ASSERT_FALSE(claw_http_resolve_redirect("https://allowed.test/", "http://allowed.test/", target, sizeof(target)));
    TEST_ASSERT_FALSE(claw_http_resolve_redirect("https://allowed.test/", "file:evil", target, sizeof(target)));
}

TEST_CASE("http client handles payloads, headers, redirects, streaming, timeouts and memory pressure", "[http]")
{
    start_lua_fixture();
    claw_test_lua_expect_file("http_contract.lua", NULL, CLAW_LUA_JOB_DONE, NULL);

    // Run slow-file streaming with explicit long job timeout to verify io_timeout_ms renewal across chunks.
    claw_lua_job_id_t slow_id;
    const claw_lua_request_t slow_req = {
        .code = "local s=require('storage'); local p=s.join_path(s.get_root_dir(),'slow.bin');"
        "local r,e=require('http').request{url='https://allowed.test/slow-file',output_path=p,"
        " timeout_ms=160000,io_timeout_ms=20000}; assert(r,e and e.message);"
        "local f <close> = assert(io.open(p,'rb')); assert(r.bytes==13 and f:read('a')==string.rep('x',13)); return true",
        .timeout_ms = 180000,
        .timeout_set = true,
    };
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_submit(claw_test_lua_runtime(), &slow_req, claw_test_lua_context(), slow_id));
    claw_lua_job_snapshot_t snapshot = {0};
    TEST_ASSERT_EQUAL(ESP_OK, claw_lua_runtime_wait(claw_test_lua_runtime(), slow_id, claw_test_lua_context(), 180000, &snapshot));
    TEST_ASSERT_EQUAL(CLAW_LUA_JOB_DONE, snapshot.status);
    claw_lua_runtime_snapshot_free(&snapshot);

    for (unsigned attempt = 0; attempt < 20; ++attempt) {
        claw_test_lua_expect_code(
            "local held={}; for i=1,16 do held[i]=string.rep('z',25000) end;"
            "local ok,r=pcall(require('http').request,{url='https://allowed.test/large',max_bytes=70000});"
            "assert(#held==16); assert(not ok or r==nil); return true",
            NULL, CLAW_LUA_JOB_DONE, NULL);
    }

    TEST_ASSERT_EQUAL(ESP_OK, lua_module_http_configure(s_http_module, "other.test"));
    claw_test_lua_expect_code("return require('http').request({url='https://allowed.test/ok'})",
                              NULL, CLAW_LUA_JOB_FAILED, "host_denied");
    TEST_ASSERT_EQUAL(ESP_OK, lua_module_http_configure(s_http_module, HTTP_TEST_ALLOWLIST));
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
}

TEST_CASE("skills_lab_downloader fetches metadata, installs files and blocks traversal", "[http]")
{
    start_lua_fixture();
    claw_test_lua_expect_code("args={action='fetch_metadata',kind='app',id='fixture'}; return (require('installer'))",
                              NULL, CLAW_LUA_JOB_DONE, "launcher.json");
    claw_test_lua_expect_code(
        "args={action='install',kind='app',id='fixture',files={'launcher.json','scripts/main.lua','icon.bin'}};"
        "local r=require('installer'); assert(r.publication_required);"
        "local s=require('storage'); local f <close> = assert(io.open(s.get_root_dir()..'/apps/fixture/scripts/main.lua'));"
        "assert(f:read('a')=='return true'); return r",
        NULL, CLAW_LUA_JOB_DONE, NULL);
    unsigned calls_before = mock_http_calls();
    claw_test_lua_expect_code(
        "args={action='install',kind='app',id='fixture',files={'launcher.json','../bad'}}; return (require('installer'))",
        NULL, CLAW_LUA_JOB_FAILED, NULL);
    TEST_ASSERT_EQUAL_UINT(calls_before, mock_http_calls());
}
