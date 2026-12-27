/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdio.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "lua_driver_i2c.h"
#include "unity.h"

// Free on ESP32-S3 DevKitC; with nothing attached the script covers the bus API and skips device I/O.
#define I2C_TEST_PORT    0
#define I2C_TEST_SDA     4
#define I2C_TEST_SCL     5
#define I2C_ARGS_BYTES   64

CLAW_TEST_LUA_EMBEDDED(i2c_scan_rw_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("i2c_scan_rw.lua", i2c_scan_rw_lua),
};

static const claw_hw_resource_config_t s_resources[] = {{.resource = "i2c_bus:0"}, {.resource = "gpio:4"}, {.resource = "gpio:5"}};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_driver_i2c_register(runtime);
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

TEST_CASE("i2c bus validates arguments, scans and closes idempotently", "[i2c]")
{
    char args[I2C_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"port\":%d,\"sda\":%d,\"scl\":%d}", I2C_TEST_PORT, I2C_TEST_SDA, I2C_TEST_SCL) < (int)sizeof(args));
    claw_test_lua_expect_file("i2c_scan_rw.lua", args, CLAW_LUA_JOB_DONE, NULL);
}
