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
    bool smooth;        /*!< imageSmoothingEnabled */
} lua_display_image_draw_t;

/**
 * @brief Add drawImage() and blit() to the method table on top of the stack
 *
 * @param[in] L            Lua state with the method table on top
 */
void lua_display_image_add_methods(lua_State *L);

#ifdef __cplusplus
}
#endif
