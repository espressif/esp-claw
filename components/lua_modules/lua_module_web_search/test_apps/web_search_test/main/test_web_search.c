/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_web_search.h"
#include "mock_http_client.h"
#include "unity.h"

#define WEB_SEARCH_TEST_PROVIDER "brave"

CLAW_TEST_LUA_EMBEDDED(web_search_unconfigured_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("web_search_unconfigured.lua", web_search_unconfigured_lua),
};

static lua_search_module_handle_t s_search_module;

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    const lua_module_web_search_config_t config = {.provider = WEB_SEARCH_TEST_PROVIDER, .api_key = ""};
    return lua_module_web_search_register(runtime, &config, &s_search_module);
}

void claw_test_case_setup(void)
{
    s_search_module = NULL;
    mock_http_reset();
    const claw_test_lua_config_t config = {
        .scripts = s_scripts,
        .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]),
        .install = install,
    };
    claw_test_lua_begin(&config);
    TEST_ASSERT_NOT_NULL(s_search_module);
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    s_search_module = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, err);
    TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
}

TEST_CASE("web_search validates queries and reports a missing API key", "[web_search]")
{
    claw_test_lua_expect_file("web_search_unconfigured.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("web_search parses brave, tavily and bocha responses and handles errors and key rotation", "[web_search]")
{
    static const char *const k_providers[] = {"brave", "tavily", "bocha"};

    for (size_t i = 0; i < sizeof(k_providers) / sizeof(k_providers[0]); ++i) {
        lua_module_web_search_config_t cfg = {.provider = k_providers[i], .api_key = "test-key"};
        TEST_ASSERT_EQUAL(ESP_OK, lua_module_web_search_configure(s_search_module, &cfg));

        claw_test_lua_expect_code(
            "local r=require('web_search').search({query='test'}); assert(#r==1 and r[1].description=='a\\0b'); return true",
            NULL, CLAW_LUA_JOB_DONE, NULL);
        claw_test_lua_expect_code("return require('web_search').search({query='malformed'})",
                                  NULL, CLAW_LUA_JOB_FAILED, "invalid_response");

        unsigned calls_before = mock_http_calls();
        claw_test_lua_expect_code("return require('web_search').search({query='provider_redirect'})",
                                  NULL, CLAW_LUA_JOB_FAILED, "provider_error");
        TEST_ASSERT_EQUAL_UINT(calls_before + 1, mock_http_calls());

        claw_test_lua_expect_code("return require('web_search').search({query='LONGQUERY'..string.rep('x',1000)})",
                                  NULL, CLAW_LUA_JOB_DONE, NULL);

        cfg.api_key = "";
        TEST_ASSERT_EQUAL(ESP_OK, lua_module_web_search_configure(s_search_module, &cfg));
        claw_test_lua_expect_code("return require('web_search').search({query='test'})",
                                  NULL, CLAW_LUA_JOB_FAILED, "not_configured");

        cfg.api_key = "rotated-key";
        TEST_ASSERT_EQUAL(ESP_OK, lua_module_web_search_configure(s_search_module, &cfg));
        claw_test_lua_expect_code("return require('web_search').search({query='test'})",
                                  NULL, CLAW_LUA_JOB_DONE, NULL);

        TEST_ASSERT_EQUAL_UINT(0, mock_http_active());
    }
}
