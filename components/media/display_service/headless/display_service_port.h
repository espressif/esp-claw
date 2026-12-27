/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#include "display_service.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Platform hooks behind the headless display service
 *
 *        Each headless platform (linux target, web simulator) links exactly one implementation.
 */

/**
 * @brief Report the emulated panel properties used when the service starts
 *
 * @param[out] info  Panel width, height, bits per pixel, interface and touch availability
 */
void display_service_port_get_info(display_service_info_t *info);

/**
 * @brief Start driving lv_timer_handler() for the started display
 *
 * @note Called without the display lock. The driver must take display_service_lock() around LVGL calls.
 *
 * @param[in] task_period_ms  Maximum sleep between LVGL timer runs
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Driver start failure
 */
esp_err_t display_service_port_start(uint32_t task_period_ms);

/**
 * @brief Stop the LVGL driver; returns after it no longer touches LVGL
 *
 * @note Called without the display lock.
 */
void display_service_port_stop(void);

/**
 * @brief Present a pixel rectangle on the emulated panel
 *
 * @note Called while holding the display lock.
 *
 * @param[in] frame   Rectangle with exclusive end coordinates, pixels and a non-zero row stride
 * @param[in] format  LV_COLOR_FORMAT_RGB565 (little-endian) or LV_COLOR_FORMAT_XRGB8888
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Presentation failure
 */
esp_err_t display_service_port_present(const display_service_raw_blit_t *frame, lv_color_format_t format);

/**
 * @brief Sample the current touch contacts
 *
 * @note Called from the LVGL driver while holding the display lock.
 *
 * @param[out] points      Contact points in display pixels
 * @param[in]  max_points  Capacity of points
 *
 * @return Number of contacts written; zero when released
 */
uint8_t display_service_port_read_touch(display_service_touch_point_t *points, uint8_t max_points);

#ifdef __cplusplus
}
#endif
