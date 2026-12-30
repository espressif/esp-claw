/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>

#include "esp_err.h"

typedef struct display_service_raw_te *display_service_raw_te_t;

/**
 * @brief Create a PCNT-based TE edge tracker in stopped state for RAW scan synchronization.
 */
esp_err_t display_service_raw_te_create(int gpio, int height, size_t row_bytes, display_service_raw_te_t *out);

/**
 * @brief Start TE edge tracking when entering RAW display mode.
 */
esp_err_t display_service_raw_te_start(display_service_raw_te_t te);

/**
 * @brief Stop TE edge tracking when leaving RAW display mode.
 */
void display_service_raw_te_stop(display_service_raw_te_t te);

/**
 * @brief Stop and release the TE tracker.
 */
void display_service_raw_te_delete(display_service_raw_te_t te);

/**
 * @brief Reset the active frame anchor before the first blit of a frame.
 */
void display_service_raw_te_begin_frame(display_service_raw_te_t te);

/**
 * @brief Wait until writing [y_start, y_end) fits safely behind the panel scan.
 */
esp_err_t display_service_raw_te_wait(display_service_raw_te_t te, int y_start, int y_end, size_t bytes);
