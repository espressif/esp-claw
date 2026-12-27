/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_json.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(json_roundtrip_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("json_roundtrip.lua", json_roundtrip_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_json_register(runtime);
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("json round-trips null, integers, UTF-8 and rejects malformed input", "[json]")
{
    claw_test_lua_expect_file("json_roundtrip.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
}
