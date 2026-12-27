/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include "canvas2d.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Vector path made of contours of lines, quadratic and cubic curves and arcs
 *
 *        Curves are flattened when added, within CANVAS2D_PATH_TOLERANCE user units, so a drawing scale above 1
 *        enlarges the flattening error by the same factor. Paths are independent of any canvas and are drawn
 *        under the canvas transform current at draw time.
 */
typedef struct canvas2d_path_t *canvas2d_path_handle_t;

/**
 * @brief Maximum distance in user units between a curve and its flattened polyline
 */
#define CANVAS2D_PATH_TOLERANCE 0.2f

/**
 * @brief Maximum number of points one path can hold
 */
#define CANVAS2D_PATH_MAX_POINTS 16384

/**
 * @brief Path configuration
 */
typedef struct {
    canvas2d_alloc_fn_t alloc; /*!< Allocator for the path object and its points; NULL uses realloc/free */
    void *alloc_ctx;           /*!< Context passed to alloc */
} canvas2d_path_config_t;

/**
 * @brief Create an empty path
 *
 * @param[in]  config      Path configuration, or NULL for the default allocator
 * @param[out] ret_handle  Created path
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  ret_handle is NULL
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t canvas2d_path_create(const canvas2d_path_config_t *config, canvas2d_path_handle_t *ret_handle);

/**
 * @brief Delete a path and its points
 *
 * @param[in] path  Path handle, NULL is ignored
 */
void canvas2d_path_delete(canvas2d_path_handle_t path);

/**
 * @brief Remove every contour while keeping the allocated capacity
 *
 * @param[in] path  Path handle
 */
void canvas2d_path_reset(canvas2d_path_handle_t path);

/**
 * @brief Start a new contour at (x, y)
 *
 * @param[in] path  Path handle
 * @param[in] x     X coordinate, finite
 * @param[in] y     Y coordinate, finite
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path is NULL or a coordinate is not finite
 *       - ESP_ERR_INVALID_SIZE  The path would exceed CANVAS2D_PATH_MAX_POINTS
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t canvas2d_path_move_to(canvas2d_path_handle_t path, float x, float y);

/**
 * @brief Add a straight segment to (x, y), starting a contour there if none is open
 *
 * @param[in] path  Path handle
 * @param[in] x     X coordinate, finite
 * @param[in] y     Y coordinate, finite
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path is NULL or a coordinate is not finite
 *       - ESP_ERR_INVALID_SIZE  The path would exceed CANVAS2D_PATH_MAX_POINTS
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t canvas2d_path_line_to(canvas2d_path_handle_t path, float x, float y);

/**
 * @brief Add a quadratic Bezier curve with control point (cx, cy) ending at (x, y)
 *
 * @param[in] path  Path handle
 * @param[in] cx    Control X, finite
 * @param[in] cy    Control Y, finite
 * @param[in] x     End X, finite
 * @param[in] y     End Y, finite
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    path is NULL or a coordinate is not finite
 *       - ESP_ERR_INVALID_STATE  No contour is open
 *       - ESP_ERR_INVALID_SIZE   The path would exceed CANVAS2D_PATH_MAX_POINTS
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t canvas2d_path_quad_to(canvas2d_path_handle_t path, float cx, float cy, float x, float y);

/**
 * @brief Add a cubic Bezier curve with control points (c1x, c1y) and (c2x, c2y) ending at (x, y)
 *
 * @param[in] path  Path handle
 * @param[in] c1x   First control X, finite
 * @param[in] c1y   First control Y, finite
 * @param[in] c2x   Second control X, finite
 * @param[in] c2y   Second control Y, finite
 * @param[in] x     End X, finite
 * @param[in] y     End Y, finite
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    path is NULL or a coordinate is not finite
 *       - ESP_ERR_INVALID_STATE  No contour is open
 *       - ESP_ERR_INVALID_SIZE   The path would exceed CANVAS2D_PATH_MAX_POINTS
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t canvas2d_path_cubic_to(canvas2d_path_handle_t path, float c1x, float c1y, float c2x, float c2y, float x,
                                 float y);

/**
 * @brief Add a circular arc, connected to the open contour by a straight segment or starting a new one
 *
 *        Angles are radians increasing clockwise on screen. As in HTML Canvas, the arc runs from start_angle
 *        to end_angle in the requested direction; a difference of at least a full turn in that direction
 *        draws a full circle, otherwise the sweep is the difference wrapped into [0, 2 pi).
 *
 * @param[in] path              Path handle
 * @param[in] cx                Center X, finite
 * @param[in] cy                Center Y, finite
 * @param[in] radius            Radius, finite and non-negative
 * @param[in] start_angle       Start angle, finite
 * @param[in] end_angle         End angle, finite
 * @param[in] counterclockwise  Sweep counter-clockwise on screen instead of clockwise
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path is NULL, a value is not finite, or radius is negative
 *       - ESP_ERR_INVALID_SIZE  The path would exceed CANVAS2D_PATH_MAX_POINTS
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t canvas2d_path_arc(canvas2d_path_handle_t path, float cx, float cy, float radius, float start_angle,
                            float end_angle, bool counterclockwise);

/**
 * @brief Close the open contour back to its first point; the next segment starts a new contour
 *
 * @param[in] path  Path handle
 */
void canvas2d_path_close(canvas2d_path_handle_t path);

/**
 * @brief Fill a path with the nonzero winding rule; open contours are closed implicitly
 *
 * @param[in] handle  Canvas handle
 * @param[in] path    Path handle
 * @param[in] paint   Paint
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   NULL argument
 *       - ESP_ERR_INVALID_SIZE  The path needs more edges than the rasterizer allows
 *       - ESP_ERR_NO_MEM        Out of memory for the edge buffer
 */
esp_err_t canvas2d_fill_path(canvas2d_handle_t handle, canvas2d_path_handle_t path, const canvas2d_paint_t *paint);

/**
 * @brief Stroke a path centered on its contours with paint width, cap and join
 *
 * @param[in] handle  Canvas handle
 * @param[in] path    Path handle
 * @param[in] paint   Paint; non-positive width draws nothing
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   NULL argument
 *       - ESP_ERR_INVALID_SIZE  The stroke needs more edges than the rasterizer allows
 *       - ESP_ERR_NO_MEM        Out of memory for the edge buffer
 */
esp_err_t canvas2d_stroke_path(canvas2d_handle_t handle, canvas2d_path_handle_t path, const canvas2d_paint_t *paint);

#ifdef __cplusplus
}
#endif
