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
#include "lua_module_mqtt.h"
#include "unity.h"

// Nothing listens on this loopback port, so the client sees a refused connection without any network.
#define MQTT_TEST_URI   "mqtt://127.0.0.1:1883"
#define MQTT_POLLS      50
#define MQTT_POLL_MS    100
#define MQTT_ARGS_BYTES 128

CLAW_TEST_LUA_EMBEDDED(mqtt_offline_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("mqtt_offline.lua", mqtt_offline_lua),
};

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    return lua_module_mqtt_register(runtime);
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

TEST_CASE("mqtt validates options and reports a refused connection", "[mqtt]")
{
    char args[MQTT_ARGS_BYTES];
    TEST_ASSERT(snprintf(args, sizeof(args), "{\"uri\":\"" MQTT_TEST_URI "\",\"polls\":%d,\"poll_ms\":%d}", MQTT_POLLS, MQTT_POLL_MS) < (int)sizeof(args));
    claw_test_lua_expect_file("mqtt_offline.lua", args, CLAW_LUA_JOB_DONE, NULL);
}
