/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum number of SNTP servers in claw_time_sync_config_t
 */
#define CLAW_TIME_SYNC_MAX_SERVERS 2

/**
 * @brief Background SNTP time synchronization handle
 *
 *        ESP-IDF SNTP is process-wide, so at most one claw_time_sync instance may exist at a time.
 *        Callbacks, contexts and server names are borrowed until claw_time_sync_delete(). Serialize all
 *        lifecycle calls; claw_time_sync_request() and claw_time_sync_get_status() may be called from any task.
 */
typedef struct claw_time_sync_t *claw_time_sync_handle_t;

/**
 * @brief Time synchronization configuration
 */
typedef struct {
    bool (*network_ready)(void *ctx);                        /*!< Optional network readiness probe; NULL assumes network is ready */
    void *network_ready_ctx;                                 /*!< Borrowed user context passed to network_ready */
    void (*on_sync_success)(bool had_valid_time, void *ctx); /*!< Optional callback invoked once valid time is synchronized or observed */
    void *on_sync_success_ctx;                               /*!< Borrowed user context passed to on_sync_success */
    const char *servers[CLAW_TIME_SYNC_MAX_SERVERS];         /*!< Borrowed SNTP server names; servers[0] is required, later NULL entries are skipped */
    uint32_t disconnected_retry_ms;                          /*!< Retry delay while network is down, in ms (1..INT_MAX) */
    uint32_t sync_retry_ms;                                  /*!< Retry delay after a failed attempt, in ms (1..INT_MAX) */
    uint32_t max_sync_wait_ms;                               /*!< Maximum wait per SNTP attempt, in ms (1..INT_MAX) */
    uint32_t resync_interval_ms;                             /*!< Periodic resynchronization interval after success, in ms (0 disables; <= INT_MAX) */
} claw_time_sync_config_t;

/**
 * @brief Default time synchronization configuration without callbacks
 */
#define CLAW_TIME_SYNC_DEFAULT_CONFIG()                     \
    {                                                       \
        .servers = {"pool.ntp.org", "time.windows.com"},    \
        .disconnected_retry_ms = 5000,                      \
        .sync_retry_ms = 30000,                             \
        .max_sync_wait_ms = 45000,                          \
        .resync_interval_ms = 6 * 60 * 60 * 1000,           \
    }

/**
 * @brief Worker activity reported by claw_time_sync_get_status()
 */
typedef enum {
    CLAW_TIME_SYNC_STATE_IDLE,            /*!< No synchronization pending */
    CLAW_TIME_SYNC_STATE_WAITING_NETWORK, /*!< Synchronization pending until the network is ready */
    CLAW_TIME_SYNC_STATE_SYNCING,         /*!< SNTP attempt in progress */
    CLAW_TIME_SYNC_STATE_RETRY_WAIT,      /*!< Last attempt failed; retrying after sync_retry_ms */
} claw_time_sync_state_t;

/**
 * @brief Snapshot of the synchronization progress
 */
typedef struct {
    claw_time_sync_state_t state; /*!< Current worker activity */
    uint32_t attempts;            /*!< Completed SNTP attempts since creation, wrapping */
    uint32_t last_success_attempt; /*!< Value of attempts when the last successful attempt completed; valid while last_sync is set */
    time_t last_sync;             /*!< Wall-clock time of the last successful synchronization, 0 if none */
    esp_err_t last_error;         /*!< Result of the last completed attempt, ESP_OK if none */
} claw_time_sync_status_t;

/**
 * @brief Create the singleton SNTP time synchronization object in the stopped state
 *
 * @param[in]  config  Time sync configuration, copied by the object
 * @param[out] out     Created handle, NULL on failure
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or out is NULL, servers[0] is NULL, or a timeout is out of range
 *       - ESP_ERR_INVALID_STATE  Another claw_time_sync instance already owns ESP-IDF SNTP
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t claw_time_sync_create(const claw_time_sync_config_t *config, claw_time_sync_handle_t *out);

/**
 * @brief Start the background SNTP synchronization worker task
 *
 *        Idempotent if already started and not stopping.
 *
 * @param[in] handle  Time sync handle
 *
 * @return
 *       - ESP_OK                 Started or already running
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Stop is already in progress
 *       - ESP_ERR_NO_MEM         Failed to create the worker task
 */
esp_err_t claw_time_sync_start(claw_time_sync_handle_t handle);

/**
 * @brief Request an immediate SNTP synchronization attempt
 *
 *        Concurrent requests coalesce into a single pending synchronization.
 *
 * @param[in]  handle       Time sync handle
 * @param[out] ret_attempt  Optional; the first attempt started after this request. The request is served once
 *                          claw_time_sync_status_t.attempts reaches this value (compare with wrap-safe subtraction).
 *
 * @return
 *       - ESP_OK                 Request queued
 *       - ESP_ERR_INVALID_STATE  handle is NULL, worker is not running, or stop is in progress
 */
esp_err_t claw_time_sync_request(claw_time_sync_handle_t handle, uint32_t *ret_attempt);

/**
 * @brief Read the current synchronization progress
 *
 * @param[in]  handle  Time sync handle
 * @param[out] out     Status snapshot
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or out is NULL
 */
esp_err_t claw_time_sync_get_status(claw_time_sync_handle_t handle, claw_time_sync_status_t *out);

/**
 * @brief Signal the worker task to stop and wait up to wait_ms for it to exit
 *
 *        A timeout leaves the worker stopping; call again before claw_time_sync_delete().
 *
 * @param[in] handle   Time sync handle
 * @param[in] wait_ms  Maximum wait time in milliseconds
 *
 * @return
 *       - ESP_OK               Worker stopped or was never started
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 *       - ESP_ERR_TIMEOUT      Worker did not exit before wait_ms
 */
esp_err_t claw_time_sync_stop(claw_time_sync_handle_t handle, uint32_t wait_ms);

/**
 * @brief Delete a stopped time synchronization object and release SNTP ownership
 *
 * @param[in] handle  Time sync handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Worker is still started
 */
esp_err_t claw_time_sync_delete(claw_time_sync_handle_t handle);

/**
 * @brief Check whether the system wall clock is past the minimum valid epoch (2024-01-01 UTC)
 *
 * @return
 *       - true   System time is valid
 *       - false  System time is unset or earlier than 2024-01-01 UTC
 */
bool claw_time_sync_is_valid(void);

#ifdef __cplusplus
}
#endif
