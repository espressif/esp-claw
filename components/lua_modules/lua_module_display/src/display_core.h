/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "display_color.h"
#include "display_raster.h"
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
    uint8_t framebuffer_count;                /*!< Number of framebuffers to allocate (1 or 2) */
} display_config_t;

/**
 * @brief Per-frame timing and dirty-region statistics
 */
typedef struct {
    uint32_t draw_us;         /*!< Elapsed time from display_begin() to display_present(), in microseconds */
    uint32_t present_us;      /*!< Panel submission time during display_present(), in microseconds */
    uint32_t sync_us;         /*!< Back-buffer dirty synchronization time in display_begin(), in microseconds */
    size_t dirty_pixels;      /*!< Pixels submitted in the last display_present() */
    size_t dirty_rects;       /*!< Dirty rectangles submitted in the last display_present() */
    size_t submitted_bytes;   /*!< Bytes submitted in the last display_present() */
    size_t framebuffer_bytes; /*!< Total allocated framebuffer memory in bytes */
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
 * @param[in] clear   If true, fill the framebuffer with color before drawing
 * @param[in] color   Clear color used when clear is true
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, or a frame is already active
 */
esp_err_t display_begin(display_handle_t handle, bool clear, display_color_t color);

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
 * @brief Push the current translation and clip rectangle onto the state stack
 *
 * @param[in] handle  Display handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, no frame is active, or state stack is full
 */
esp_err_t display_save(display_handle_t handle);

/**
 * @brief Pop the most recently saved translation and clip rectangle
 *
 * @param[in] handle  Display handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, no frame is active, or state stack is empty
 */
esp_err_t display_restore(display_handle_t handle);

/**
 * @brief Offset the active drawing origin by (dx, dy)
 *
 * @param[in] handle  Display handle
 * @param[in] dx      Horizontal translation delta in pixels
 * @param[in] dy      Vertical translation delta in pixels
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, no frame is active, or translation overflows int
 */
esp_err_t display_translate(display_handle_t handle, int dx, int dy);

/**
 * @brief Intersect the active clip rectangle with the specified rectangle
 *
 * @param[in] handle  Display handle
 * @param[in] x       Rectangle X coordinate in logical pixels
 * @param[in] y       Rectangle Y coordinate in logical pixels
 * @param[in] w       Rectangle width in pixels (must be >= 0)
 * @param[in] h       Rectangle height in pixels (must be >= 0)
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL, or w or h is negative
 *       - ESP_ERR_INVALID_STATE  Not called from the owning task, or no frame is active
 */
esp_err_t display_clip(display_handle_t handle, int x, int y, int w, int h);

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
 * @brief Get the raster view for the active frame
 *
 * @param[in] handle  Display handle
 *
 * @return Pointer to the active draw raster, or NULL if no frame is active on the owning task
 */
display_raster_t *display_draw_view(display_handle_t handle);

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
