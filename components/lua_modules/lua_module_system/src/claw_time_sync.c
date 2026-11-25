/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_time_sync.h"
#include <limits.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include "claw_task.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#define TIME_MIN_VALID_EPOCH 1704067200
#define TIME_DISCONNECTED_RETRY_MS 5000
#define TIME_SYNC_RETRY_MS 30000
#define TIME_SYNC_MAX_WAIT_MS 45000
#define TIME_WAIT_SLICE_MS 100
#define TIME_STOP_POLL_MS 10
#define TIME_TASK_STACK_BYTES 4096
#define TIME_TASK_PRIORITY 5
#define TIME_PRIMARY_SERVER "pool.ntp.org"
#define TIME_SECONDARY_SERVER "time.windows.com"

struct claw_time_sync_t {
    claw_time_sync_config_t config;
    SemaphoreHandle_t wake;
    atomic_bool running;
    atomic_bool stopping;
    atomic_bool requested;
    bool started; // Owned by the host's serialized lifecycle calls.
};
static atomic_flag s_sntp_owner = ATOMIC_FLAG_INIT; // Reservation of the SDK singleton, not service state.
static const char *TAG = "claw_time_sync";

bool claw_time_sync_is_valid(void)
{
    return time(NULL) >= TIME_MIN_VALID_EPOCH;
}

static esp_err_t time_synchronize(claw_time_sync_handle_t handle)
{
#if CONFIG_LWIP_SNTP_MAX_SERVERS > 1
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2, ESP_SNTP_SERVER_LIST(TIME_PRIMARY_SERVER, TIME_SECONDARY_SERVER));
#else
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(TIME_PRIMARY_SERVER);
#endif
    esp_err_t err = esp_netif_sntp_init(&config);
    if (err != ESP_OK) {
        return err;
    }
    int64_t deadline = esp_timer_get_time() + (int64_t)handle->config.max_sync_wait_ms * 1000;
    do {
        if (atomic_load(&handle->stopping)) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        err = esp_netif_sntp_sync_wait(pdMS_TO_TICKS(TIME_WAIT_SLICE_MS));
    } while (err == ESP_ERR_TIMEOUT && esp_timer_get_time() < deadline);
    esp_netif_sntp_deinit();
    if (err == ESP_OK && !claw_time_sync_is_valid()) {
        err = ESP_ERR_INVALID_STATE;
    }
    return err;
}

static void time_worker(void *ctx)
{
    claw_time_sync_handle_t handle = ctx;
    bool announced = false, pending = false;
    while (!atomic_load(&handle->stopping)) {
        bool valid = claw_time_sync_is_valid();
        pending |= atomic_exchange(&handle->requested, false) || !valid;
        uint32_t wait_ms = handle->config.sync_retry_ms;
        if (pending && handle->config.network_ready && !handle->config.network_ready(handle->config.network_ready_ctx)) {
            wait_ms = handle->config.disconnected_retry_ms;
        } else if (pending) {
            esp_err_t err = time_synchronize(handle);
            if (err == ESP_OK) {
                pending = false;
                announced = true;
                if (!atomic_load(&handle->stopping) && handle->config.on_sync_success) {
                    handle->config.on_sync_success(valid, handle->config.on_sync_success_ctx);
                }
            } else if (!atomic_load(&handle->stopping)) {
                ESP_LOGW(TAG, "Time sync failed: %s", esp_err_to_name(err));
            }
        } else if (valid && !announced) {
            announced = true;
            if (handle->config.on_sync_success) {
                handle->config.on_sync_success(true, handle->config.on_sync_success_ctx);
            }
        }
        if (!atomic_load(&handle->stopping)) {
            xSemaphoreTake(handle->wake, pdMS_TO_TICKS(wait_ms));
        }
    }
    atomic_store(&handle->running, false);
    claw_task_delete(NULL);
}

esp_err_t claw_time_sync_create(const claw_time_sync_config_t *config, claw_time_sync_handle_t *out)
{
    if (!config || !out || config->disconnected_retry_ms > INT_MAX || config->sync_retry_ms > INT_MAX || config->max_sync_wait_ms > INT_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (atomic_flag_test_and_set(&s_sntp_owner)) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_time_sync_handle_t handle = calloc(1, sizeof(*handle));
    if (!handle) {
        atomic_flag_clear(&s_sntp_owner);
        return ESP_ERR_NO_MEM;
    }
    handle->config = *config;
    if (!handle->config.disconnected_retry_ms) {
        handle->config.disconnected_retry_ms = TIME_DISCONNECTED_RETRY_MS;
    }
    if (!handle->config.sync_retry_ms) {
        handle->config.sync_retry_ms = TIME_SYNC_RETRY_MS;
    }
    if (!handle->config.max_sync_wait_ms) {
        handle->config.max_sync_wait_ms = TIME_SYNC_MAX_WAIT_MS;
    }
    handle->wake = xSemaphoreCreateCounting(1, 0);
    if (!handle->wake) {
        free(handle);
        atomic_flag_clear(&s_sntp_owner);
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&handle->running, false); atomic_init(&handle->stopping, false); atomic_init(&handle->requested, false);
    *out = handle;
    return ESP_OK;
}

esp_err_t claw_time_sync_start(claw_time_sync_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->started) {
        return atomic_load(&handle->stopping) ? ESP_ERR_INVALID_STATE : ESP_OK;
    }
    atomic_store(&handle->stopping, false); atomic_store(&handle->running, true);
    const claw_task_config_t task = {.name = "claw_time_sync", .stack_size = TIME_TASK_STACK_BYTES, .priority = TIME_TASK_PRIORITY,
                                     .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                    };
    if (claw_task_create(&task, time_worker, handle, NULL) != pdPASS) {
        atomic_store(&handle->running, false); return ESP_ERR_NO_MEM;
    }
    handle->started = true;
    return ESP_OK;
}

esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle)
{
    if (!handle || !atomic_load(&handle->running) || atomic_load(&handle->stopping)) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&handle->requested, true);
    xSemaphoreGive(handle->wake); // Coalesce concurrent requests into one pending synchronization.
    return ESP_OK;
}

esp_err_t claw_time_sync_stop(claw_time_sync_handle_t handle, uint32_t wait_ms)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    atomic_store(&handle->stopping, true); xSemaphoreGive(handle->wake);
    int64_t deadline = esp_timer_get_time() + (int64_t)wait_ms * 1000;
    while (atomic_load(&handle->running)) {
        if (esp_timer_get_time() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(TIME_STOP_POLL_MS));
    }
    handle->started = false;
    return ESP_OK;
}

esp_err_t claw_time_sync_delete(claw_time_sync_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->started || atomic_load(&handle->running)) {
        return ESP_ERR_INVALID_STATE;
    }
    vSemaphoreDelete(handle->wake); free(handle); atomic_flag_clear(&s_sntp_owner);
    return ESP_OK;
}
