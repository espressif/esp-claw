/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_driver_rmt.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; TX and RX share it, so no jumper is needed.
#define RMT_TEST_PIN          4
#define RMT_UNREGISTERED_PIN  5
#define RMT_TIMEOUT_MS        1000
#define RMT_TOLERANCE_TICKS   20
#define RMT_ARGS_BYTES        128

CLAW_TEST_LUA_EMBEDDED(rmt_same_pin_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("rmt_same_pin.lua", rmt_same_pin_lua),
};

// Shared so one job can hold the pin for both a TX and an RX channel.
static const claw_hw_resource_config_t s_resources[] = {{.resource = "gpio:4", .policy = CLAW_HW_SHARED}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_driver_rmt_register(runtime);
}

void claw_test_case_setup(void)
{
    const claw_test_lua_config_t config = {
        .scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install,
        .hw_resources = s_resources, .hw_resource_count = sizeof(s_resources) / sizeof(s_resources[0]),
    };
    claw_test_lua_begin(&config);
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

TEST_CASE("rmt receives its own symbols on a shared pin", "[rmt]")
{
    char args[RMT_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"pin\":%d,\"unregistered_pin\":%d,\"timeout_ms\":%d,\"tolerance_ticks\":%d}", RMT_TEST_PIN,
                         RMT_UNREGISTERED_PIN, RMT_TIMEOUT_MS, RMT_TOLERANCE_TICKS) < (int)sizeof(args));
    claw_test_lua_expect_file("rmt_same_pin.lua", args, CLAW_LUA_JOB_DONE, NULL);
}
