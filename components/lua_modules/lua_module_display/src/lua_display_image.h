/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "canvas2d.h"
#include "canvas2d_image.h"
#include "esp_err.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Parsed drawImage() arguments
 */
typedef struct {
    float dx, dy;       /*!< Destination top-left corner */
    float dw, dh;       /*!< Destination size, positive; ignored when natural is true */
    bool natural;       /*!< Draw the source rectangle at its natural size */
    int sx, sy, sw, sh; /*!< Source rectangle; sw and sh 0 extend to the image edge */
    uint8_t opacity;    /*!< globalAlpha scaled to [1, 255] */
    bool smooth;        /*!< imageSmoothingEnabled for draws through a rotating or mirroring transform */
} lua_display_image_draw_t;

/**
 * @brief Draw a front-end image source that is not an OffscreenCanvas
 *
 * Resolve the source first, then fetch the target with lua_display_check_canvas(): resolving it may
 * run finalizers that close the target or end its frame.
 *
 * @param[in] L       Lua state with the context at 1
 * @param[in] index   Stack index of the source
 * @param[in] format  Target pixel format
 * @param[in] draw    Parsed placement
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_NOT_SUPPORTED  The value is not an image source of this front end
 *       - Others                 Error from the source or the canvas2d draw call
 */
typedef esp_err_t (*lua_display_draw_source_fn_t)(lua_State *L, int index, canvas2d_format_t format,
                                                  const lua_display_image_draw_t *draw);

/**
 * @brief Draw an image with parsed placement; never raises a Lua error
 *
 *        Axis-aligned draws with positive scale keep the pixel-snapped nearest-neighbor path, including
 *        unscaled copies; other transforms filter as imageSmoothingEnabled selects.
 *
 * @param[in] canvas  Target canvas
 * @param[in] draw    Parsed placement
 * @param[in] image   Source image
 *
 * @return Result of the canvas2d draw call
 */
esp_err_t lua_display_draw_image(canvas2d_handle_t canvas, const lua_display_image_draw_t *draw,
                                 const canvas2d_image_t *image);

/**
 * @brief Add drawImage() and blit() to the method table on top of the stack
 *
 * @param[in] L            Lua state with the method table on top
 * @param[in] draw_source  Front-end source drawer, or NULL when only OffscreenCanvas objects are image sources
 */
void lua_display_image_add_methods(lua_State *L, lua_display_draw_source_fn_t draw_source);

#ifdef __cplusplus
}
#endif
