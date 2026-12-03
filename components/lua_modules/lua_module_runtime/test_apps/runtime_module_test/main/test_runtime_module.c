/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_module_json.h"
#include "lua_module_runtime.h"
#include "unity.h"

CLAW_TEST_LUA_EMBEDDED(agent_test_lua);
CLAW_TEST_LUA_EMBEDDED(arg_schema_lua);
CLAW_TEST_LUA_EMBEDDED(runtime_preflight_lua);

// The bundled libraries sit next to the entry script, which is the first package.path entry.
static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("agent_test.lua", agent_test_lua),
    CLAW_TEST_LUA_SCRIPT("arg_schema.lua", arg_schema_lua),
    CLAW_TEST_LUA_SCRIPT("runtime_preflight.lua", runtime_preflight_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    esp_err_t err = lua_module_json_register(runtime);
    return err == ESP_OK ? lua_module_runtime_register(runtime) : err;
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

TEST_CASE("runtime checks syntax, runs agent_test cases and lists modules", "[runtime]")
{
    claw_test_lua_expect_file("runtime_preflight.lua", NULL, CLAW_LUA_JOB_DONE, "\"passed\":2");
}

TEST_CASE("runtime context reports the caller identity without a script path for inline code", "[runtime]")
{
    claw_test_lua_expect_code("local c = require('runtime').context()\n"
                              "assert(c.principal == 'test' and c.source == 'service' and c.script_path == nil)\n"
                              "assert(type(c.job_id) == 'string' and c.max_inline_result_bytes > 0)\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
}
