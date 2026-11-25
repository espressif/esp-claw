/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"
#include "display_raster.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Loaded DFN1 bitmap font handle
 */
typedef struct display_font_t *display_font_handle_t;

/**
 * @brief Text measurement and rendering options
 */
typedef struct {
    display_font_handle_t font; /*!< Custom DFN1 font handle, or NULL to use the built-in ASCII font */
    int font_size;              /*!< Built-in ASCII height in [8, 64] with aspect-preserving rounded width;
                                     ignored for DFN1 fonts which use native metrics */
    display_color_t color;      /*!< Foreground text color */
} display_text_options_t;

/**
 * @brief Load a DFN1 bitmap font from a file
 *
 *        DFN1 little-endian header: magic[4], ascent:i16, descent:i16, default_advance:i16,
 *        reserved:u16, count:u32, fallback:u32. Each sorted glyph record contains:
 *        codepoint:u32, bitmap_offset:u32, advance:i16, x_offset:i16, y_offset:i16,
 *        width:u16, height:u16, followed by tightly packed row-aligned MSB-first 1bpp bitmaps.
 *
 * @param[in]  path      Filesystem path to the DFN1 font file
 * @param[out] ret_font  Loaded font handle
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path or ret_font is NULL
 *       - ESP_ERR_NOT_FOUND     Font file could not be opened
 *       - ESP_ERR_INVALID_SIZE  Invalid DFN1 header, file size, glyph record, or fallback codepoint
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t display_font_create(const char *path, display_font_handle_t *ret_font);

/**
 * @brief Release a loaded DFN1 font
 *
 * @param[in] font  Font handle, NULL is ignored
 */
void display_font_delete(display_font_handle_t font);

/**
 * @brief Measure UTF-8 text bounds in pixels
 *
 * @param[in]  text     UTF-8 text buffer
 * @param[in]  length   Text length in bytes
 * @param[in]  options  Font and sizing options
 * @param[out] width    Measured width in pixels
 * @param[out] height   Measured height in pixels
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, invalid UTF-8 sequence, or built-in font_size outside [8, 64]
 *       - ESP_ERR_NOT_SUPPORTED  No custom font provided and no built-in font enabled
 *       - ESP_ERR_NOT_FOUND      A codepoint has no glyph in the selected font
 *       - ESP_ERR_INVALID_SIZE   Scaled glyph width exceeds limit or layout overflows int
 */
esp_err_t display_text_measure(const char *text, size_t length, const display_text_options_t *options, int *width, int *height);

/**
 * @brief Draw UTF-8 text onto a display raster
 *
 *        All codepoints are validated before modifying the framebuffer.
 *
 * @param[in,out] r        Target raster
 * @param[in]     x        Origin X coordinate in logical pixels
 * @param[in]     y        Origin Y coordinate in logical pixels
 * @param[in]     text     UTF-8 text buffer
 * @param[in]     length   Text length in bytes
 * @param[in]     options  Font, sizing, and color options
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, invalid UTF-8 sequence, or built-in font_size outside [8, 64]
 *       - ESP_ERR_NOT_SUPPORTED  No custom font provided and no built-in font enabled
 *       - ESP_ERR_NOT_FOUND      A codepoint has no glyph in the selected font
 *       - ESP_ERR_INVALID_SIZE   Scaled glyph width exceeds limit or layout overflows int
 */
esp_err_t display_text_draw(display_raster_t *r, int x, int y, const char *text, size_t length, const display_text_options_t *options);

#ifdef __cplusplus
}
#endif
