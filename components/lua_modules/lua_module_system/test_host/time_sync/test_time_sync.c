/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_time_sync.h"
#include "esp_netif_sntp.h"
#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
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
    } return value;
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

esp_err_t esp_netif_sntp_init(const esp_sntp_config_t *config)
{
    assert(config && config->server);
    if (atomic_load(&foreign)) {
        return ESP_ERR_INVALID_STATE;
    }
    assert(!atomic_exchange(&active, true)); atomic_fetch_add(&initializes, 1); return ESP_OK;
}

esp_err_t esp_netif_sntp_sync_wait(uint32_t ticks)
{
    assert(atomic_load(&active)); usleep(ticks * 1000);
    if (!atomic_load(&succeed)) {
        return ESP_ERR_TIMEOUT;
    }
    atomic_store(&current_epoch, 1794538123); return ESP_OK;
}

void esp_netif_sntp_deinit(void)
{
    assert(atomic_exchange(&active, false));
    atomic_fetch_add(&deinitializes, 1);
}

static void wait_at_least(atomic_uint *counter, unsigned value)
{
    for (unsigned i = 0; i < 3000 && atomic_load(counter) < value; ++i) {
        usleep(1000);
    }
    assert(atomic_load(counter) >= value);
}

int main(void)
{
    claw_time_sync_config_t config = {.network_ready = network_ready, .on_sync_success = synchronized,
                                      .disconnected_retry_ms = 10, .sync_retry_ms = 10, .max_sync_wait_ms = 150
                                     };
    claw_time_sync_handle_t service, duplicate = NULL;
    assert(claw_time_sync_create(&config, &service) == ESP_OK);
    assert(claw_time_sync_create(&config, &duplicate) == ESP_ERR_INVALID_STATE);
    assert(!duplicate && !claw_time_sync_is_valid());
    assert(claw_time_sync_request(service) == ESP_ERR_INVALID_STATE);
    assert(claw_time_sync_start(service) == ESP_OK); assert(claw_time_sync_start(service) == ESP_OK);
    assert(claw_time_sync_delete(service) == ESP_ERR_INVALID_STATE);
    assert(claw_time_sync_request(service) == ESP_OK);
    usleep(30000); assert(!atomic_load(&initializes));
    atomic_store(&online, true); atomic_store(&succeed, true);
    wait_at_least(&notifications, 1); assert(claw_time_sync_is_valid()); assert(atomic_load(&cold_notifications) == 1);
    assert(claw_time_sync_request(service) == ESP_OK); wait_at_least(&notifications, 2); assert(atomic_load(&cold_notifications) == 1);
    atomic_store(&succeed, false); unsigned before = atomic_load(&initializes);
    assert(claw_time_sync_request(service) == ESP_OK); wait_at_least(&initializes, before + 1);
    assert(claw_time_sync_stop(service, 0) == ESP_ERR_TIMEOUT);
    assert(claw_time_sync_start(service) == ESP_ERR_INVALID_STATE);
    assert(claw_time_sync_request(service) == ESP_ERR_INVALID_STATE);
    assert(claw_time_sync_stop(service, 2000) == ESP_OK); assert(!atomic_load(&active));
    assert(atomic_load(&deinitializes) == atomic_load(&initializes));
    assert(claw_time_sync_start(service) == ESP_OK);
    wait_at_least(&notifications, 3); // Valid clock is announced without another SNTP client.
    unsigned stopped = atomic_load(&deinitializes);
    atomic_store(&foreign, true); assert(claw_time_sync_request(service) == ESP_OK); usleep(30000);
    assert(claw_time_sync_stop(service, 2000) == ESP_OK);
    assert(atomic_load(&deinitializes) == stopped); // Never deinitialize another owner's SDK client.
    assert(claw_time_sync_delete(service) == ESP_OK);
    atomic_store(&foreign, false);
    assert(claw_time_sync_create(&config, &service) == ESP_OK); assert(claw_time_sync_delete(service) == ESP_OK);
    puts("Time service singleton, readiness, resync, cancellation and lifecycle passed"); return 0;
}
