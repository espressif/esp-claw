/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "canvas2d.h"
#include "display_service.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Raw framebuffer display handle
 *
 *        Bound to the FreeRTOS task that creates it; drawing and query operations require the
 *        owning task unless detached via display_detach_for_cleanup().
 */
typedef struct display_t *display_handle_t;

/**
 * @brief Framebuffer pixel format
 */
typedef enum {
    DISPLAY_PIXEL_FORMAT_RGB565 = 0, /*!< 16-bit RGB565 */
    DISPLAY_PIXEL_FORMAT_RGB888,     /*!< 24-bit RGB888 */
} display_pixel_format_t;

/**
 * @brief Display creation configuration
 */
typedef struct {
    display_service_session_handle_t session; /*!< Valid exclusive raw display service session; closed on delete */
    display_service_info_t info;              /*!< Panel dimensions and bits-per-pixel matching pixel_format */
    display_pixel_format_t pixel_format;      /*!< Framebuffer pixel format */
    uint8_t framebuffer_count;                /*!< Most framebuffers to allocate (1 or 2); with 2, a second that does not fit
                                                   falls back to one. Panels that lend their own switchable framebuffers
                                                   are drawn into directly. display_get_config() reports the count used */
} display_config_t;

/**
 * @brief Per-frame timing and dirty-region statistics
 */
typedef struct {
    uint32_t draw_us;         /*!< Elapsed time from display_begin() to display_present(), in microseconds */
    uint32_t present_us;      /*!< Time spent in display_present(), including diff_us, in microseconds */
    uint32_t sync_us;         /*!< Back-buffer dirty synchronization time in display_begin(), in microseconds */
    uint32_t diff_us;         /*!< Portion of present_us spent finding the changed pixels; 0 when not compared */
    size_t dirty_pixels;      /*!< Pixels of the area the last frame updated: its dirty area, or the whole screen */
    size_t dirty_rects;       /*!< Rectangles of that area */
    size_t submitted_bytes;   /*!< Bytes copied to the panel in the last display_present(); unchanged pixels are
                                   skipped when the frame was compared; 0 for a framebuffer switch */
    size_t framebuffer_bytes; /*!< Framebuffer memory allocated by the display, in bytes */
} display_stats_t;

/**
 * @brief Create a raw framebuffer display bound to the current task
 *
 * @param[in]  config      Display configuration
 * @param[out] ret_handle  Created display handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config, ret_handle or config->session is NULL, or dimensions/format/framebuffer_count invalid
 *       - ESP_ERR_INVALID_STATE  config->session is not valid
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t display_create(const display_config_t *config, display_handle_t *ret_handle);

/**
 * @brief Close the display session and free all framebuffers
 *
 * @param[in] handle  Display handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from a task other than the owning task while attached
 *       - Others                 Error from display_service_close()
 */
esp_err_t display_delete(display_handle_t handle);

/**
 * @brief Detach a display handle from its owning task for terminal cleanup
 *
 *        Owner-only terminal handoff; the recipient may only call display_delete() on the
 *        detached handle.
 *
 * @param[in] handle  Display handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Called from a task other than the owning task
 */
esp_err_t display_detach_for_cleanup(display_handle_t handle);

/**
 * @brief Begin a new frame for drawing
 *
 * @param[in] handle  Display handle
 * @param[in] clear    If true, fill the framebuffer with color before drawing
 * @param[in] color    Clear color used when clear is true
 * @param[in] discard  If true, the frame starts from undefined pixels instead of the previous image; the caller
 *                     repaints everything it shows, which skips the back-buffer synchronization
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, or a frame is already active
 */
esp_err_t display_begin(display_handle_t handle, bool clear, canvas2d_color_t color, bool discard);

/**
 * @brief Present the active frame to the display panel
 *
 * @param[in]  handle   Display handle
 * @param[in]  full     If true, submit the full framebuffer instead of dirty rectangles only
 * @param[out] updated  Set to true if pixels were submitted to the panel, false if nothing changed
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle or updated is NULL
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, or no frame is active
 *       - Others                 Error from display_service_session_raw_blit()
 */
esp_err_t display_present(display_handle_t handle, bool full, bool *updated);

/**
 * @brief Check whether a frame is currently active on the owning task
 *
 * @param[in] handle  Display handle
 *
 * @return
 *       - true   Called from the owning task and a frame is active
 *       - false  Otherwise
 */
bool display_frame_active(display_handle_t handle);

/**
 * @brief Check whether the active frame started from black instead of the last presented image
 *
 *        True for the first frame and after lent panel framebuffers were taken over while RAW mode was suspended;
 *        a frame begun with clear or discard never restores the previous image and reports false.
 *
 * @param[in] handle  Display handle
 *
 * @return
 *       - true   Called from the owning task, a frame is active and it does not hold the previous image
 *       - false  Otherwise
 */
bool display_frame_lost(display_handle_t handle);

/**
 * @brief Get the drawing canvas of the active frame
 *
 *        The canvas targets the draw framebuffer and reports every write to the frame's dirty region; its
 *        translation, clip and state stack reset at each display_begin().
 *
 * @param[in] handle  Display handle
 *
 * @return Canvas handle, or NULL if no frame is active on the owning task
 */
canvas2d_handle_t display_canvas(display_handle_t handle);

/**
 * @brief Get the immutable display configuration
 *
 * @param[in] handle  Display handle
 *
 * @return Pointer to the display configuration, or NULL if handle is NULL or not called from the owning task
 */
const display_config_t *display_get_config(display_handle_t handle);

/**
 * @brief Get the most recent frame statistics
 *
 * @param[in] handle  Display handle
 *
 * @return Pointer to the statistics structure, or NULL if handle is NULL or not called from the owning task
 */
const display_stats_t *display_get_stats(display_handle_t handle);

/**
 * @brief Borrow the last completed visible framebuffer on the owning task
 *
 *        Unavailable while a frame is active or before the first frame has been presented.
 *
 * @param[in]  handle  Display handle
 * @param[out] pixels  Borrowed pointer to the visible framebuffer pixels
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    pixels is NULL
 *       - ESP_ERR_INVALID_STATE  handle is NULL, not on owning task, a frame is active, or no frame has been presented
 */
esp_err_t display_snapshot(display_handle_t handle, const uint8_t **pixels);

#ifdef __cplusplus
}
#endif
