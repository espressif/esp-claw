/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_web_search.h"
#include "unity.h"

#define WEB_SEARCH_TEST_PROVIDER "brave"

CLAW_TEST_LUA_EMBEDDED(web_search_unconfigured_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("web_search_unconfigured.lua", web_search_unconfigured_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    const lua_module_web_search_config_t config = {.provider = WEB_SEARCH_TEST_PROVIDER, .api_key = ""};
    lua_search_module_handle_t handle = NULL;
    return lua_module_web_search_register(runtime, &config, &handle);
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("web_search validates queries and reports a missing API key", "[web_search]")
{
    claw_test_lua_expect_file("web_search_unconfigured.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}
