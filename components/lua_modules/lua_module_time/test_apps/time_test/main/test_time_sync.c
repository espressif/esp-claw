/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_service_ref.h"
#include "claw_test_lua.h"
#include "claw_time_sync.h"
#include "lua_module_time.h"
#include "esp_netif_sntp.h"
#include "unity.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static atomic_bool online, succeed, active, foreign;
static atomic_uint initializes, deinitializes, notifications, cold_notifications;
static atomic_long current_epoch;
time_t time(time_t *out)
{
    time_t value = atomic_load(&current_epoch);
    if (out) {
        *out = value;
    }
    return value;
}

static bool network_ready(void *ctx)
{
    (void)ctx;
    return atomic_load(&online);
}

static void synchronized(bool had_valid, void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&notifications, 1);
    if (!had_valid) {
        atomic_fetch_add(&cold_notifications, 1);
    }
}

esp_err_t __wrap_esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    assert(config && config->num_of_servers == 2 && !strcmp(config->servers[0], "primary.test") && !strcmp(config->servers[1], "secondary.test"));
    if (atomic_load(&foreign)) {
        return ESP_ERR_INVALID_STATE;
    }
    assert(!atomic_exchange(&active, true));
    atomic_fetch_add(&initializes, 1);
    return ESP_OK;
}

esp_err_t __wrap_esp_netif_sntp_sync_wait(uint32_t ticks)
{
    assert(atomic_load(&active));
    usleep(ticks * 1000);
    if (!atomic_load(&succeed)) {
        return ESP_ERR_TIMEOUT;
    }
    atomic_store(&current_epoch, 1794538123);
    return ESP_OK;
}

void __wrap_esp_netif_sntp_deinit(void)
{
    assert(atomic_exchange(&active, false));
    atomic_fetch_add(&deinitializes, 1);
}

static void wait_at_least(atomic_uint *counter, unsigned value)
{
    for (unsigned i = 0; i < 3000 && atomic_load(counter) < value; ++i) {
        usleep(1000);
    }
    TEST_ASSERT_GREATER_OR_EQUAL_UINT(value, atomic_load(counter));
}

static void reset_probes(void)
{
    atomic_store(&online, false);
    atomic_store(&succeed, false);
    atomic_store(&active, false);
    atomic_store(&foreign, false);
    atomic_store(&initializes, 0);
    atomic_store(&deinitializes, 0);
    atomic_store(&notifications, 0);
    atomic_store(&cold_notifications, 0);
    atomic_store(&current_epoch, 0);
}

static claw_time_sync_config_t test_config(void)
{
    claw_time_sync_config_t config = CLAW_TIME_SYNC_DEFAULT_CONFIG();
    TEST_ASSERT(config.servers[0] && config.resync_interval_ms);
    config.network_ready = network_ready;
    config.on_sync_success = synchronized;
    config.servers[0] = "primary.test";
    config.servers[1] = "secondary.test";
    config.disconnected_retry_ms = 10;
    config.sync_retry_ms = 10;
    config.max_sync_wait_ms = 150;
    config.resync_interval_ms = 0;
    return config;
}

TEST_CASE("time sync covers singleton, readiness, status, cancellation and lifecycle", "[time]")
{
    reset_probes();
    claw_time_sync_config_t config = test_config();
    claw_time_sync_config_t invalid = config;
    invalid.servers[0] = NULL;
    claw_time_sync_handle_t service, duplicate = NULL;
    TEST_ASSERT(claw_time_sync_create(&invalid, &service) == ESP_ERR_INVALID_ARG);
    invalid = config;
    invalid.sync_retry_ms = 0;
    TEST_ASSERT(claw_time_sync_create(&invalid, &service) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(claw_time_sync_create(&config, &service) == ESP_OK);
    TEST_ASSERT(claw_time_sync_create(&config, &duplicate) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(!duplicate && !claw_time_sync_is_valid());
    TEST_ASSERT(claw_time_sync_request(service, NULL) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_time_sync_start(service) == ESP_OK);
    TEST_ASSERT(claw_time_sync_start(service) == ESP_OK);
    TEST_ASSERT(claw_time_sync_delete(service) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_time_sync_request(service, NULL) == ESP_OK);
    usleep(30000);
    TEST_ASSERT(!atomic_load(&initializes));
    claw_time_sync_status_t status;
    TEST_ASSERT(claw_time_sync_get_status(service, &status) == ESP_OK);
    TEST_ASSERT(status.state == CLAW_TIME_SYNC_STATE_WAITING_NETWORK && status.attempts == 0 && status.last_sync == 0);
    atomic_store(&online, true);
    atomic_store(&succeed, true);
    wait_at_least(&notifications, 1);
    TEST_ASSERT(claw_time_sync_is_valid());
    TEST_ASSERT(atomic_load(&cold_notifications) == 1);
    TEST_ASSERT(claw_time_sync_get_status(service, &status) == ESP_OK);
    TEST_ASSERT(status.attempts == 1 && status.last_success_attempt == 1 && status.last_error == ESP_OK && status.last_sync == 1794538123);
    uint32_t target = 0;
    TEST_ASSERT(claw_time_sync_request(service, &target) == ESP_OK && target == 2);
    wait_at_least(&notifications, 2);
    TEST_ASSERT(claw_time_sync_get_status(service, &status) == ESP_OK && status.attempts == target);
    TEST_ASSERT(atomic_load(&cold_notifications) == 1);
    atomic_store(&succeed, false);
    unsigned before = atomic_load(&initializes);
    TEST_ASSERT(claw_time_sync_request(service, NULL) == ESP_OK);
    wait_at_least(&initializes, before + 1);
    TEST_ASSERT(claw_time_sync_stop(service, 0) == ESP_ERR_TIMEOUT);
    TEST_ASSERT(claw_time_sync_start(service) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_time_sync_request(service, NULL) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_time_sync_stop(service, 2000) == ESP_OK);
    TEST_ASSERT(!atomic_load(&active));
    TEST_ASSERT(atomic_load(&deinitializes) == atomic_load(&initializes));
    unsigned stopped = atomic_load(&deinitializes);
    atomic_store(&online, false);
    TEST_ASSERT(claw_time_sync_start(service) == ESP_OK);
    wait_at_least(&notifications, 3); // A valid clock is announced before the startup sync can run.
    usleep(30000);
    TEST_ASSERT(claw_time_sync_get_status(service, &status) == ESP_OK);
    TEST_ASSERT(status.state == CLAW_TIME_SYNC_STATE_WAITING_NETWORK); // A retained clock is still resynchronized once per start.
    TEST_ASSERT(claw_time_sync_request(service, &target) == ESP_OK && target == status.attempts + 1); // Attempt aborted by stop was settled.
    atomic_store(&foreign, true);
    atomic_store(&online, true);
    usleep(30000);
    TEST_ASSERT(claw_time_sync_get_status(service, &status) == ESP_OK);
    TEST_ASSERT(status.last_error == ESP_ERR_INVALID_STATE && status.last_sync == 1794538123 && status.state != CLAW_TIME_SYNC_STATE_IDLE); // Retrying, never idle
    TEST_ASSERT(claw_time_sync_stop(service, 2000) == ESP_OK);
    TEST_ASSERT(atomic_load(&deinitializes) == stopped); // Never deinitialize another owner's SDK client.
    TEST_ASSERT(claw_time_sync_delete(service) == ESP_OK);
    atomic_store(&foreign, false);
}

TEST_CASE("time sync resynchronizes a valid clock periodically", "[time]")
{
    reset_probes();
    claw_time_sync_config_t config = test_config();
    claw_time_sync_handle_t service;
    config.resync_interval_ms = 20;
    TEST_ASSERT(claw_time_sync_create(&config, &service) == ESP_OK);
    atomic_store(&online, true);
    atomic_store(&succeed, true);
    unsigned before = atomic_load(&initializes);
    TEST_ASSERT(claw_time_sync_start(service) == ESP_OK);
    wait_at_least(&initializes, before + 2);
    TEST_ASSERT(claw_time_sync_stop(service, 2000) == ESP_OK);
    TEST_ASSERT(claw_time_sync_delete(service) == ESP_OK);
}

static claw_service_ref_handle_t s_lua_time_sync;
static claw_time_sync_handle_t s_lua_service;

static esp_err_t install_time_with_sync(claw_lua_runtime_handle_t runtime, void *ctx)
{
    const lua_module_time_config_t config = {.time_sync = ctx};
    return lua_module_time_register(runtime, &config);
}

TEST_CASE("time.sync reflects enabled and disabled time sync service refs", "[time]")
{
    reset_probes();
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_create(&s_lua_time_sync));

    claw_time_sync_config_t sync_config = test_config();
    TEST_ASSERT_EQUAL(ESP_OK, claw_time_sync_create(&sync_config, &s_lua_service));
    atomic_store(&online, true);
    atomic_store(&succeed, true);
    TEST_ASSERT_EQUAL(ESP_OK, claw_time_sync_start(s_lua_service));
    wait_at_least(&notifications, 1);

    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(s_lua_time_sync, s_lua_service));
    const claw_test_lua_config_t lua_config = {
        .install = install_time_with_sync,
        .install_ctx = s_lua_time_sync,
    };
    claw_test_lua_begin(&lua_config);

    claw_test_lua_expect_code(
        "local t=require('time')\n"
        "local c=t.clock(); assert(c.valid and c.time==nil and c.sync.state=='idle')\n"
        "local before=c.sync.attempts\n"
        "assert(t.sync({wait_ms=1000}))\n"
        "assert(t.sync())\n"
        "assert(t.sync({wait_ms=1000}))\n"
        "assert(not pcall(t.sync, {wait_ms=-1}))\n"
        "c=t.clock(); assert(c.sync.attempts>=before+2 and c.sync.last_sync==os.time())\n"
        "return true",
        NULL, CLAW_LUA_JOB_DONE, NULL);

    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_set(s_lua_time_sync, NULL));
    claw_test_lua_expect_code(
        "local t=require('time')\n"
        "local r,e=t.sync(); assert(r==nil and e.code=='disabled')\n"
        "assert(t.clock().sync.state=='disabled')\n"
        "return true",
        NULL, CLAW_LUA_JOB_DONE, NULL);

    TEST_ASSERT_EQUAL(ESP_OK, claw_test_lua_end());
    TEST_ASSERT_EQUAL(ESP_OK, claw_time_sync_stop(s_lua_service, 2000));
    TEST_ASSERT_EQUAL(ESP_OK, claw_time_sync_delete(s_lua_service));
    s_lua_service = NULL;
    TEST_ASSERT_EQUAL(ESP_OK, claw_service_ref_delete(s_lua_time_sync));
    s_lua_time_sync = NULL;
}
