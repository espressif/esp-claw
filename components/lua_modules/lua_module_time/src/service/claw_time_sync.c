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
#define TIME_WAIT_SLICE_MS 100
#define TIME_TASK_STACK_BYTES 4096
#define TIME_TASK_PRIORITY 5

struct claw_time_sync_t {
    claw_time_sync_config_t config;
    SemaphoreHandle_t wake;
    SemaphoreHandle_t exited;
    SemaphoreHandle_t status_lock;
    claw_time_sync_status_t status; // Guarded by status_lock.
    uint32_t started_attempts;      // Guarded by status_lock; leads status.attempts while an attempt runs.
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

static void time_set_state(claw_time_sync_handle_t handle, claw_time_sync_state_t state)
{
    xSemaphoreTake(handle->status_lock, portMAX_DELAY);
    handle->status.state = state;
    xSemaphoreGive(handle->status_lock);
}

static void time_begin_attempt(claw_time_sync_handle_t handle)
{
    xSemaphoreTake(handle->status_lock, portMAX_DELAY);
    handle->status.state = CLAW_TIME_SYNC_STATE_SYNCING;
    handle->started_attempts++;
    xSemaphoreGive(handle->status_lock);
}

static void time_finish_attempt(claw_time_sync_handle_t handle, esp_err_t err)
{
    xSemaphoreTake(handle->status_lock, portMAX_DELAY);
    handle->status.state = err == ESP_OK ? CLAW_TIME_SYNC_STATE_IDLE : CLAW_TIME_SYNC_STATE_RETRY_WAIT;
    handle->status.attempts++;
    handle->status.last_error = err;
    if (err == ESP_OK) {
        handle->status.last_sync = time(NULL);
        handle->status.last_success_attempt = handle->status.attempts;
    }
    xSemaphoreGive(handle->status_lock);
}

static esp_err_t time_synchronize(claw_time_sync_handle_t handle)
{
    esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(handle->config.servers[0]);
    config.num_of_servers = 0;
    for (size_t i = 0; i < CLAW_TIME_SYNC_MAX_SERVERS && config.num_of_servers < CONFIG_LWIP_SNTP_MAX_SERVERS; ++i) {
        if (handle->config.servers[i]) {
            config.servers[config.num_of_servers++] = handle->config.servers[i];
        }
    }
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

static void time_announce(claw_time_sync_handle_t handle, bool had_valid_time)
{
    if (!atomic_load(&handle->stopping) && handle->config.on_sync_success) {
        handle->config.on_sync_success(had_valid_time, handle->config.on_sync_success_ctx);
    }
}

static void time_worker(void *ctx)
{
    claw_time_sync_handle_t handle = ctx;
    const uint32_t interval_ms = handle->config.resync_interval_ms;
    // Sync once per start even with a valid clock: time kept across a reset may have drifted.
    bool announced = false, pending = true;
    int64_t resync_at = 0;
    while (!atomic_load(&handle->stopping)) {
        bool valid = claw_time_sync_is_valid();
        if (valid && !announced) {
            announced = true;
            time_announce(handle, true);
        }
        bool resync_due = interval_ms && resync_at && esp_timer_get_time() >= resync_at;
        pending |= atomic_exchange(&handle->requested, false) || !valid || resync_due;
        TickType_t wait = interval_ms ? pdMS_TO_TICKS(interval_ms) : portMAX_DELAY;
        if (pending && handle->config.network_ready && !handle->config.network_ready(handle->config.network_ready_ctx)) {
            time_set_state(handle, CLAW_TIME_SYNC_STATE_WAITING_NETWORK);
            wait = pdMS_TO_TICKS(handle->config.disconnected_retry_ms);
        } else if (pending) {
            time_begin_attempt(handle);
            esp_err_t err = time_synchronize(handle);
            // Settle every started attempt, even when stopping, so request targets stay reachable after a restart.
            time_finish_attempt(handle, err);
            if (atomic_load(&handle->stopping)) {
                break;
            }
            if (err == ESP_OK) {
                pending = false;
                announced = true;
                resync_at = esp_timer_get_time() + (int64_t)interval_ms * 1000;
                time_announce(handle, valid);
            } else {
                ESP_LOGW(TAG, "Time sync failed: %s", esp_err_to_name(err));
                wait = pdMS_TO_TICKS(handle->config.sync_retry_ms);
            }
        }
        if (!atomic_load(&handle->stopping)) {
            xSemaphoreTake(handle->wake, wait);
        }
    }
    atomic_store(&handle->running, false);
    xSemaphoreGive(handle->exited);
    claw_task_delete(NULL);
}

static bool time_config_valid(const claw_time_sync_config_t *config)
{
    return config->servers[0] && config->disconnected_retry_ms && config->disconnected_retry_ms <= INT_MAX &&
           config->sync_retry_ms && config->sync_retry_ms <= INT_MAX && config->max_sync_wait_ms &&
           config->max_sync_wait_ms <= INT_MAX && config->resync_interval_ms <= INT_MAX;
}

static void time_free(claw_time_sync_handle_t handle)
{
    if (handle->wake) {
        vSemaphoreDelete(handle->wake);
    }
    if (handle->exited) {
        vSemaphoreDelete(handle->exited);
    }
    if (handle->status_lock) {
        vSemaphoreDelete(handle->status_lock);
    }
    free(handle);
}

esp_err_t claw_time_sync_create(const claw_time_sync_config_t *config, claw_time_sync_handle_t *out)
{
    if (!config || !out || !time_config_valid(config)) {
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
    handle->wake = xSemaphoreCreateCounting(1, 0);
    handle->exited = xSemaphoreCreateCounting(1, 0);
    handle->status_lock = xSemaphoreCreateMutex();
    if (!handle->wake || !handle->exited || !handle->status_lock) {
        time_free(handle);
        atomic_flag_clear(&s_sntp_owner);
        return ESP_ERR_NO_MEM;
    }
    atomic_init(&handle->running, false);
    atomic_init(&handle->stopping, false);
    atomic_init(&handle->requested, false);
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
    atomic_store(&handle->stopping, false);
    atomic_store(&handle->running, true);
    time_set_state(handle, CLAW_TIME_SYNC_STATE_IDLE); // A stopped worker may have left a stale state.
    const claw_task_config_t task = {.name = "claw_time_sync", .stack_size = TIME_TASK_STACK_BYTES, .priority = TIME_TASK_PRIORITY,
                                     .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                                    };
    if (claw_task_create(&task, time_worker, handle, NULL) != pdPASS) {
        atomic_store(&handle->running, false);
        return ESP_ERR_NO_MEM;
    }
    handle->started = true;
    return ESP_OK;
}

esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle, uint32_t *ret_attempt)
{
    if (!handle || !atomic_load(&handle->running) || atomic_load(&handle->stopping)) {
        return ESP_ERR_INVALID_STATE;
    }
    // Setting the flag before reading the counter means the next attempt to start always observes this request.
    xSemaphoreTake(handle->status_lock, portMAX_DELAY);
    atomic_store(&handle->requested, true);
    if (ret_attempt) {
        *ret_attempt = handle->started_attempts + 1;
    }
    xSemaphoreGive(handle->status_lock);
    xSemaphoreGive(handle->wake); // Coalesce concurrent requests into one pending synchronization.
    return ESP_OK;
}

esp_err_t claw_time_sync_get_status(claw_time_sync_handle_t handle, claw_time_sync_status_t *out)
{
    if (!handle || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(handle->status_lock, portMAX_DELAY);
    *out = handle->status;
    xSemaphoreGive(handle->status_lock);
    return ESP_OK;
}

esp_err_t claw_time_sync_stop(claw_time_sync_handle_t handle, uint32_t wait_ms)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!handle->started) {
        return ESP_OK;
    }
    atomic_store(&handle->stopping, true);
    xSemaphoreGive(handle->wake);
    if (xSemaphoreTake(handle->exited, pdMS_TO_TICKS(wait_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    handle->started = false;
    return ESP_OK;
}

esp_err_t claw_time_sync_delete(claw_time_sync_handle_t handle)
{
    if (!handle) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->started) {
        return ESP_ERR_INVALID_STATE;
    }
    time_free(handle);
    atomic_flag_clear(&s_sntp_owner);
    return ESP_OK;
}
