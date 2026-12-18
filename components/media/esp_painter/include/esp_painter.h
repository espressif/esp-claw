/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "esp_painter_font.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Canvas pixel color format
 */
typedef enum {
    ESP_PAINTER_COLOR_FORMAT_RGB565, /*!< 16-bit RGB565 */
    ESP_PAINTER_COLOR_FORMAT_RGB888, /*!< 24-bit RGB888 */
    ESP_PAINTER_COLOR_FORMAT_YUV420, /*!< YUV420 (requires PPA support) */
    ESP_PAINTER_COLOR_FORMAT_YUV422, /*!< YUV422 (requires PPA support) */
} esp_painter_color_format_t;

/**
 * @brief Named palette colors for text drawing
 */
typedef enum {
    ESP_PAINTER_COLOR_BLACK,       /*!< Black (#000000) */
    ESP_PAINTER_COLOR_NAVY,        /*!< Navy (#000080) */
    ESP_PAINTER_COLOR_DARKGREEN,   /*!< Dark green (#008000) */
    ESP_PAINTER_COLOR_DARKCYAN,    /*!< Dark cyan (#008080) */
    ESP_PAINTER_COLOR_MAROON,      /*!< Maroon (#800000) */
    ESP_PAINTER_COLOR_PURPLE,      /*!< Purple (#800080) */
    ESP_PAINTER_COLOR_OLIVE,       /*!< Olive (#808000) */
    ESP_PAINTER_COLOR_LIGHTGREY,   /*!< Light grey (#C0C0C0) */
    ESP_PAINTER_COLOR_DARKGREY,    /*!< Dark grey (#808080) */
    ESP_PAINTER_COLOR_BLUE,        /*!< Blue (#0000FF) */
    ESP_PAINTER_COLOR_GREEN,       /*!< Green (#00FF00) */
    ESP_PAINTER_COLOR_CYAN,        /*!< Cyan (#00FFFF) */
    ESP_PAINTER_COLOR_RED,         /*!< Red (#FF0000) */
    ESP_PAINTER_COLOR_MAGENTA,     /*!< Magenta (#FF00FF) */
    ESP_PAINTER_COLOR_YELLOW,      /*!< Yellow (#FFFF00) */
    ESP_PAINTER_COLOR_WHITE,       /*!< White (#FFFFFF) */
    ESP_PAINTER_COLOR_ORANGE,      /*!< Orange (#FFA500) */
    ESP_PAINTER_COLOR_GREENYELLOW, /*!< Green-yellow (#ADFF2F) */
    ESP_PAINTER_COLOR_PINK,        /*!< Pink (#FFC0CB) */
} esp_painter_color_t;

/**
 * @brief Pack 8-bit R, G, B channels into a 16-bit RGB565 value
 */
#define RGB565(r,g,b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

/**
 * @brief Pack 8-bit R, G, B channels into a 24-bit RGB888 value
 */
#define RGB888(r,g,b) (((r) << 16) | ((g) << 8) | (b))

/**
 * @brief Painter instance handle
 *
 *        Renders bitmap ASCII strings into caller-supplied pixel buffers.
 */
typedef void* esp_painter_handle_t;

/**
 * @brief Painter initialization configuration
 */
typedef struct {
    struct {
        uint16_t width;  /*!< Canvas width in pixels */
        uint16_t height; /*!< Canvas height in pixels */
    } canvas;                                      /*!< Target canvas dimensions */
    esp_painter_color_format_t color_format;       /*!< Target buffer color format */
    const esp_painter_basic_font_t *default_font;  /*!< Default bitmap font used when font argument is NULL */
    bool swap_rgb565;                              /*!< Swap RGB565 byte order when writing pixels */
} esp_painter_config_t;

/**
 * @brief Initialize a painter instance
 *
 * @param[in]  config  Painter configuration, copied internally
 * @param[out] handle  Created painter handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    config or handle is NULL
 *       - ESP_ERR_NO_MEM         Out of memory
 *       - ESP_ERR_NOT_SUPPORTED  YUV color format requested without PPA support
 */
esp_err_t esp_painter_init(esp_painter_config_t *config, esp_painter_handle_t *handle);

/**
 * @brief Draw an ASCII string into a canvas buffer using a named color
 *
 * @param[in]     handle       Painter handle
 * @param[in,out] buffer       Target pixel buffer
 * @param[in]     buffer_size  Size of buffer in bytes
 * @param[in]     x            Starting X coordinate in pixels
 * @param[in]     y            Starting Y coordinate in pixels
 * @param[in]     font         Bitmap font, or NULL to use default_font
 * @param[in]     color        Named foreground color
 * @param[in]     text         NUL-terminated ASCII string
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, missing font, out-of-bounds (x, y), or non-ASCII character
 *       - ESP_ERR_INVALID_SIZE   Target buffer is too small
 *       - ESP_ERR_NOT_SUPPORTED  Color format is not supported
 *       - ESP_ERR_NO_MEM         Out of memory (PPA path)
 */
esp_err_t esp_painter_draw_string(esp_painter_handle_t handle, uint8_t *buffer, uint32_t buffer_size,
                                  uint16_t x, uint16_t y, const esp_painter_basic_font_t *font,
                                  esp_painter_color_t color, const char* text);

/**
 * @brief Render an ASCII string into a tightly sized RGB565 text buffer using a raw RGB565 color
 *
 *        Validates (x, y) against canvas bounds and renders the measured text bounding box
 *        starting at offset (0, 0) in buffer.
 *
 * @param[in]     handle       Painter handle (configured for ESP_PAINTER_COLOR_FORMAT_RGB565)
 * @param[in,out] buffer       Destination RGB565 buffer sized for the measured text bounding box
 * @param[in]     buffer_size  Size of buffer in bytes
 * @param[in]     x            Bounds-checked X coordinate in pixels
 * @param[in]     y            Bounds-checked Y coordinate in pixels
 * @param[in]     font         Bitmap font, or NULL to use default_font
 * @param[in]     color565     16-bit RGB565 foreground color
 * @param[in]     text         NUL-terminated ASCII string
 *
 * @return
 *       - ESP_OK                 On success (including empty text)
 *       - ESP_ERR_INVALID_ARG    NULL argument, missing font, out-of-bounds (x, y), or non-ASCII character
 *       - ESP_ERR_NOT_SUPPORTED  Painter color format is not ESP_PAINTER_COLOR_FORMAT_RGB565
 *       - ESP_ERR_INVALID_SIZE   buffer_size is smaller than the measured RGB565 text area
 */
esp_err_t esp_painter_draw_string_rgb565(esp_painter_handle_t handle, uint8_t *buffer, uint32_t buffer_size,
                                         uint16_t x, uint16_t y, const esp_painter_basic_font_t *font,
                                         uint16_t color565, const char *text);

/**
 * @brief Format a printf-style ASCII string and draw it into a canvas buffer
 *
 * @param[in]     handle       Painter handle
 * @param[in,out] buffer       Target pixel buffer
 * @param[in]     buffer_size  Size of buffer in bytes
 * @param[in]     x            Starting X coordinate in pixels
 * @param[in]     y            Starting Y coordinate in pixels
 * @param[in]     font         Bitmap font, or NULL to use default_font
 * @param[in]     color        Named foreground color
 * @param[in]     fmt          printf-style format string (truncated to CONFIG_ESP_PAINTER_FORMAT_SIZE_MAX - 1 bytes)
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, missing font, out-of-bounds (x, y), or non-ASCII character
 *       - ESP_ERR_INVALID_SIZE   Target buffer is too small
 *       - ESP_ERR_NOT_SUPPORTED  Color format is not supported
 *       - ESP_ERR_NO_MEM         Out of memory (PPA path)
 */
esp_err_t esp_painter_draw_string_format(esp_painter_handle_t handle, uint8_t *buffer, uint32_t buffer_size,
                                         uint16_t x, uint16_t y, const esp_painter_basic_font_t *font,
                                         esp_painter_color_t color, const char* fmt, ...);

/**
 * @brief Deinitialize a painter instance and free its resources
 *
 * @param[in] handle  Painter handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL
 */
esp_err_t esp_painter_deinit(esp_painter_handle_t handle);

#ifdef __cplusplus
}
#endif
