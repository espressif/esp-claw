/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "lua_module_net.h"
#include "unity.h"

// lwIP's loopback interface answers DNS literals and pings without any network.
#define NET_TEST_HOST        "127.0.0.1"
#define NET_PING_COUNT       2
#define NET_PING_INTERVAL_MS 100
#define NET_PING_TIMEOUT_MS  500
#define NET_ARGS_BYTES       128

CLAW_TEST_LUA_EMBEDDED(net_loopback_lua);
CLAW_TEST_LUA_EMBEDDED(net_diagnose_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("net_loopback.lua", net_loopback_lua),
    CLAW_TEST_LUA_SCRIPT("net_diagnose.lua", net_diagnose_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_net_register(runtime);
}

void claw_test_case_setup(void)
{
    esp_err_t err = esp_netif_init();
    TEST_ASSERT(err == ESP_OK || err == ESP_ERR_INVALID_STATE);
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    esp_err_t err = claw_test_lua_end();
    esp_event_loop_delete_default();
    TEST_ASSERT_EQUAL(ESP_OK, err);
}

TEST_CASE("net resolves and pings the loopback address", "[net]")
{
    char args[NET_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"host\":\"" NET_TEST_HOST "\",\"count\":%d,\"interval_ms\":%d,\"timeout_ms\":%d}", NET_PING_COUNT,
                         NET_PING_INTERVAL_MS, NET_PING_TIMEOUT_MS) < (int)sizeof(args));
    claw_test_lua_expect_file("net_loopback.lua", args, CLAW_LUA_JOB_DONE, NULL);
}

TEST_CASE("net_diagnose example reports each step against the loopback address", "[net][example]")
{
    char args[NET_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"host\":\"" NET_TEST_HOST "\",\"count\":%d}", NET_PING_COUNT) < (int)sizeof(args));
    claw_test_lua_expect_file("net_diagnose.lua", args, CLAW_LUA_JOB_DONE, "\"loss_percent\":0");
}
