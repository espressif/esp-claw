/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>
#include <string.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "lua_module_wifi.h"
#include "unity.h"
#include "wifi_manager.h"

#define WIFI_TEST_OPERATION 7

CLAW_TEST_LUA_EMBEDDED(wifi_contract_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("wifi_contract.lua", wifi_contract_lua),
};

// Settings owner double: the requested SSID selects the outcome of the switch.
typedef struct {
    char ssid[WIFI_MANAGER_SSID_SIZE];
    char password[64];
    esp_err_t result;
    bool finishes;
} fake_settings_t;

static wifi_manager_handle_t s_wifi; // Created once: the driver is process-wide
static fake_settings_t s_settings;
static bool s_with_connector;

static esp_err_t fake_submit(void *ctx, const char *ssid, const char *password, uint32_t *operation)
{
    fake_settings_t *settings = ctx;
    if (!strcmp(ssid, "busy")) {
        return ESP_ERR_INVALID_STATE;
    }
    strlcpy(settings->ssid, ssid, sizeof(settings->ssid));
    strlcpy(settings->password, password, sizeof(settings->password));
    settings->finishes = strcmp(ssid, "pending") != 0;
    settings->result = !strcmp(ssid, "auth-fail") ? ESP_ERR_WIFI_PASSWORD : !strcmp(ssid, "missing") ? ESP_ERR_WIFI_SSID :
                       !strcmp(ssid, "no-ip") ? ESP_ERR_TIMEOUT : ESP_OK;
    *operation = WIFI_TEST_OPERATION;
    return ESP_OK;
}

static esp_err_t fake_poll(void *ctx, uint32_t operation, bool *done, esp_err_t *result)
{
    const fake_settings_t *settings = ctx;
    if (operation != WIFI_TEST_OPERATION) {
        return ESP_ERR_NOT_FOUND;
    }
    *done = settings->finishes;
    *result = settings->finishes ? settings->result : ESP_OK;
    return ESP_OK;
}

static esp_err_t install(claw_lua_runtime_handle_t runtime, void *ctx)
{
    (void)ctx;
    lua_module_wifi_config_t config = {.wifi = s_wifi};
    if (s_with_connector) {
        config.connector = (lua_module_wifi_connector_t) {
            .submit = fake_submit, .poll = fake_poll, .ctx = &s_settings
        };
    }
    return lua_module_wifi_register(runtime, &config);
}

static void start_wifi(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, esp_netif_init());
    TEST_ASSERT_EQUAL(ESP_OK, esp_event_loop_create_default());
    const wifi_manager_config_t config = WIFI_MANAGER_DEFAULT_CONFIG();
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_create(&config, &s_wifi));
    // No station SSID: the manager provisions through its open SoftAP only.
    const wifi_settings_t settings = {.ap_behavior = "keep"};
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_start(s_wifi, &settings));
}

void claw_test_case_setup(void)
{
    if (!s_wifi) {
        start_wifi();
    }
    s_with_connector = true;
    memset(&s_settings, 0, sizeof(s_settings));
}

void claw_test_case_teardown(void)
{
    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
}

static void begin(void)
{
    const claw_test_lua_config_t config = {.scripts = s_scripts, .script_count = sizeof(s_scripts) / sizeof(s_scripts[0]), .install = install};
    claw_test_lua_begin(&config);
}

TEST_CASE("wifi reports status, scans and maps switch failures", "[wifi]")
{
    begin();
    claw_test_lua_expect_file("wifi_contract.lua", NULL, CLAW_LUA_JOB_DONE, NULL);
    // The last switch attempt reached the settings owner unchanged.
    TEST_ASSERT_EQUAL_STRING("auth-fail", s_settings.ssid);
    TEST_ASSERT_EQUAL_STRING("secret123", s_settings.password);
}

TEST_CASE("wifi.connect is absent without a settings owner", "[wifi]")
{
    s_with_connector = false;
    begin();
    claw_test_lua_expect_code("local wifi = require('wifi')\n"
                              "assert(wifi.connect == nil and wifi.status and wifi.scan)\n"
                              "return true", NULL, CLAW_LUA_JOB_DONE, NULL);
}
