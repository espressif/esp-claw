/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_restart.h"
#include "claw_task.h"
#include "test_task_probe.h"
#include "unity.h"
#include <assert.h>
#include <stdatomic.h>
#include <unistd.h>

static atomic_uint restarts, prepares, commits;
// Fired schedulers stay shutting down forever, as on a device; keep them reachable for the leak checker.
static claw_restart_handle_t fired[2];

// The restart worker must not reboot the test; it records the request and ends like the device would stop running it.
void __wrap_esp_restart(void)
{
    atomic_fetch_add(&restarts, 1);
    claw_task_delete(NULL);
    __builtin_unreachable();
}

static esp_err_t prepare(void *ctx)
{
    assert(ctx == &prepares);
    atomic_fetch_add(&prepares, 1);
    return ESP_OK;
}

static esp_err_t commit(void *ctx)
{
    atomic_fetch_add(&commits, 1);
    return *(esp_err_t *)ctx;
}

static claw_restart_config_t restart_config(void)
{
    atomic_store(&restarts, 0);
    atomic_store(&prepares, 0);
    atomic_store(&commits, 0);
    return (claw_restart_config_t) {
        .prepare = prepare, .ctx = &prepares
    };
}

static void wait_restarts(unsigned expected)
{
    for (int i = 0; i < 2000 && atomic_load(&restarts) < expected; ++i) {
        usleep(1000);
    }
    TEST_ASSERT(atomic_load(&restarts) == expected && atomic_load(&prepares) == expected);
}

TEST_CASE("restart cancellation, worker failure and teardown never restart", "[restart]")
{
    const claw_restart_config_t cfg = restart_config();
    claw_restart_handle_t restart;
    TEST_ASSERT(claw_restart_create(NULL, &restart) == ESP_ERR_INVALID_ARG);
    TEST_ASSERT(claw_restart_create(&cfg, &restart) == ESP_OK);
    TEST_ASSERT(claw_restart_cancel(restart) == ESP_ERR_NOT_FOUND);
    test_task_fail_next();
    TEST_ASSERT(claw_restart_request(restart, 10, "no worker") == ESP_ERR_NO_MEM);
    TEST_ASSERT(claw_restart_cancel(restart) == ESP_ERR_NOT_FOUND);
    TEST_ASSERT(claw_restart_request(restart, 20, "cancelled") == ESP_OK);
    TEST_ASSERT(claw_restart_request(restart, 20, "second") == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_restart_delete(restart) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_restart_cancel(restart) == ESP_OK);
    usleep(60000);
    TEST_ASSERT(atomic_load(&restarts) == 0);
    esp_err_t result = ESP_FAIL;
    TEST_ASSERT(claw_restart_request_committed(restart, 10, "commit fails", commit, &result) == ESP_FAIL);
    TEST_ASSERT(atomic_load(&commits) == 1 && claw_restart_cancel(restart) == ESP_ERR_NOT_FOUND);
    usleep(40000);
    TEST_ASSERT(atomic_load(&restarts) == 0);
    TEST_ASSERT(claw_restart_delete(restart) == ESP_OK);
}

TEST_CASE("restart commits once and cannot be cancelled or replaced", "[restart]")
{
    const claw_restart_config_t cfg = restart_config();
    esp_err_t result = ESP_OK;
    TEST_ASSERT(claw_restart_create(&cfg, &fired[0]) == ESP_OK);
    TEST_ASSERT(claw_restart_request_committed(fired[0], 30, "format", commit, &result) == ESP_OK);
    TEST_ASSERT(claw_restart_cancel(fired[0]) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_restart_replace(fired[0], 0, "settings") == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_restart_request(fired[0], 0, "lua") == ESP_ERR_INVALID_STATE);
    wait_restarts(1);
    TEST_ASSERT(claw_restart_cancel(fired[0]) == ESP_ERR_INVALID_STATE);
    TEST_ASSERT(claw_restart_delete(fired[0]) == ESP_ERR_INVALID_STATE);
}

TEST_CASE("restart replace shortens a long cancellable delay", "[restart]")
{
    const claw_restart_config_t cfg = restart_config();
    TEST_ASSERT(claw_restart_create(&cfg, &fired[1]) == ESP_OK);
    TEST_ASSERT(claw_restart_request(fired[1], 24 * 60 * 60 * 1000, "lua") == ESP_OK);
    TEST_ASSERT(claw_restart_replace(fired[1], 20, "settings") == ESP_OK);
    wait_restarts(1);
}
