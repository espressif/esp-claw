/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include <stddef.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Initialize the selected board's LCD, touch and backlight for the Unity fixture
 *
 * @return ESP_OK on success, ESP_ERR_INVALID_STATE when already initialized, or a Board Manager error
 */
esp_err_t audio_test_ui_create(void);

/** @brief Fail the next color submission from the Unity-owned display fixture. */
void audio_test_ui_fail_next_color(void);

/**
 * @brief Stop the display service and release board devices after all Lua jobs have ended
 */
void audio_test_ui_destroy(void);

/** @brief LCD submissions and periodically sampled whole-system resource usage */
typedef struct {
    uint32_t calls;        /*!< Successful bitmap submissions */
    uint32_t bytes;        /*!< Submitted pixel bytes */
    uint32_t errors;       /*!< Rejected submissions */
    uint32_t internal_min; /*!< Sampled minimum free internal heap */
    uint32_t psram_min;    /*!< Sampled minimum free PSRAM */
    uint32_t internal_largest_min; /*!< Sampled minimum largest internal block */
    uint32_t psram_largest_min; /*!< Sampled minimum largest PSRAM block */
    uint32_t app_tracks_peak; /*!< Sampled maximum occupied application tracks */
    uint32_t stack_sample_errors; /*!< Task snapshots that exceeded capacity */
    uint32_t tasks_peak;   /*!< Sampled maximum task count */
    uint32_t first_ms;     /*!< First successful submission uptime */
    uint32_t last_ms;      /*!< Last successful submission uptime */
} audio_test_ui_stats_t;

/**
 * @brief Read LCD counters and resource observations
 *
 * @param[out] out Snapshot destination; NULL is ignored
 */
void audio_test_ui_stats(audio_test_ui_stats_t *out);

#define AUDIO_TEST_UI_MAX_TASKS 128

/** @brief Stable value fields retained after a sampled task has exited. */
typedef struct {
    uint32_t task_id; /*!< FreeRTOS task instance number */
    uint32_t priority; /*!< Sampled priority */
    uint32_t minimum_free_bytes; /*!< Minimum observed stack headroom */
} audio_test_stack_stats_t;

/**
 * @brief Copy collected task stack observations without borrowing kernel pointers
 * @param[out] out Destination array; NULL returns zero
 * @param[in] capacity Maximum copied entries
 * @return Number of copied entries
 */
size_t audio_test_ui_copy_stacks(audio_test_stack_stats_t *out, size_t capacity);

#ifdef __cplusplus
}
#endif
