/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdbool.h>
#include <stdatomic.h>
#include <string.h>

#include "claw_test_lua.h"
#include "claw_test_runner.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lua_module_wifi.h"
#include "unity.h"
#include "wifi_manager.h"

#define WIFI_TEST_OPERATION 7

CLAW_TEST_LUA_EMBEDDED(wifi_contract_lua);

static const claw_test_lua_script_t s_scripts[] = {
    CLAW_TEST_LUA_SCRIPT("wifi_contract.lua", wifi_contract_lua),
};

// Accelerate the station timer but run the actual callback on the ESP timer task.
#define TEST_TIMER_US 50000ULL
#define RETRY_DELAY_US 10000000ULL
#define IP_DEADLINE_US 20000000ULL
#define TEST_WAIT_MS 3000
static esp_timer_handle_t s_station_timer;
static struct {
    atomic_bool enabled;
    atomic_uint retries, deadlines;
    atomic_uint installs, connects, disconnects;
} s_radio;

esp_err_t __real_esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out);
esp_err_t __real_esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us);
esp_err_t __real_esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *config);
esp_err_t __real_esp_wifi_connect(void);
esp_err_t __real_esp_wifi_disconnect(void);

esp_err_t __wrap_esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out)
{
    esp_err_t err = __real_esp_timer_create(args, out);
    if (err == ESP_OK && args->name && !strcmp(args->name, "wifi_reconnect")) {
        s_station_timer = *out;
    }
    return err;
}

esp_err_t __wrap_esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us)
{
    if (timer == s_station_timer && s_radio.enabled) {
        if (timeout_us == RETRY_DELAY_US) {
            ++s_radio.retries;
        } else if (timeout_us == IP_DEADLINE_US) {
            ++s_radio.deadlines;
        }
        timeout_us = TEST_TIMER_US;
    }
    return __real_esp_timer_start_once(timer, timeout_us);
}

esp_err_t __wrap_esp_wifi_set_config(wifi_interface_t interface, wifi_config_t *config)
{
    if (s_radio.enabled && interface == WIFI_IF_STA) {
        return ++s_radio.installs == 1 ? ESP_ERR_NO_MEM : ESP_OK;
    }
    return __real_esp_wifi_set_config(interface, config);
}

esp_err_t __wrap_esp_wifi_connect(void)
{
    if (s_radio.enabled) {
        return ++s_radio.connects == 1 ? ESP_ERR_WIFI_STATE : ESP_OK;
    }
    return __real_esp_wifi_connect();
}

esp_err_t __wrap_esp_wifi_disconnect(void)
{
    if (s_radio.enabled) {
        ++s_radio.disconnects;
        return ESP_OK;
    }
    return __real_esp_wifi_disconnect();
}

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
    // The station starts idle so that provisioning and scans share APSTA.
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
    if (s_radio.enabled) {
        const wifi_settings_t idle = {.ap_behavior = "keep"};
        esp_err_t err = wifi_manager_apply_settings(s_wifi, &idle, WIFI_MANAGER_APPLY_DIRECT);
        s_radio.enabled = false;
        s_radio.retries = s_radio.deadlines = 0;
        s_radio.installs = s_radio.connects = s_radio.disconnects = 0;
        TEST_ASSERT_EQUAL(ESP_OK, err);
    }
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
    wifi_mode_t mode;
    TEST_ASSERT_EQUAL(ESP_OK, esp_wifi_get_mode(&mode));
    TEST_ASSERT_EQUAL(WIFI_MODE_APSTA, mode);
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

TEST_CASE("First station retries setup, synchronous connect failures and missing IP events", "[wifi]")
{
    const wifi_settings_t settings = {.wifi_ssid = "test-network", .ap_behavior = "keep"};
    TEST_ASSERT_NOT_NULL(s_station_timer);
    s_radio.enabled = true;
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, wifi_manager_apply_settings(s_wifi, &settings, WIFI_MANAGER_APPLY_DIRECT));
    TickType_t start = xTaskGetTickCount();
    while (s_radio.connects < 3 && xTaskGetTickCount() - start < pdMS_TO_TICKS(TEST_WAIT_MS)) {
        vTaskDelay(1);
    }
    TEST_ASSERT_EQUAL_UINT(2, s_radio.installs);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(3, s_radio.connects);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(3, s_radio.retries);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(3, s_radio.deadlines);
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(1, s_radio.disconnects);
    wifi_manager_status_t status;
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_get_status(s_wifi, &status));
    TEST_ASSERT_FALSE(status.sta_connected);
}

TEST_CASE("Clearing credentials cancels a pending driver installation", "[wifi]")
{
    const wifi_settings_t settings = {.wifi_ssid = "test-network", .ap_behavior = "keep"};
    const wifi_settings_t idle = {.ap_behavior = "keep"};
    s_radio.enabled = true;
    TEST_ASSERT_EQUAL(ESP_ERR_NO_MEM, wifi_manager_apply_settings(s_wifi, &settings, WIFI_MANAGER_APPLY_DIRECT));
    TEST_ASSERT_EQUAL(ESP_OK, wifi_manager_apply_settings(s_wifi, &idle, WIFI_MANAGER_APPLY_DIRECT));
    TEST_ASSERT_FALSE(esp_timer_is_active(s_station_timer));
    TEST_ASSERT_EQUAL_UINT(0, s_radio.connects);
}
