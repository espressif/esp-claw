/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "canvas2d.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Loaded DFN1 bitmap font or TrueType/OpenType vector font
 *
 *        A vector font caches rasterized glyphs, so drawing and measuring with it mutate the font; use one font
 *        from one task at a time.
 */
typedef struct canvas2d_font_t *canvas2d_font_handle_t;

/**
 * @brief Smallest built-in font size in pixels
 */
#define CANVAS2D_FONT_MIN_SIZE 8

/**
 * @brief Largest built-in font size, and the DFN1 line height, glyph size and advance limit, in pixels
 */
#define CANVAS2D_FONT_MAX_SIZE 64

/**
 * @brief Largest vector font pixel size
 */
#define CANVAS2D_FONT_VECTOR_MAX_SIZE 160

/**
 * @brief Text measurement and rendering options
 */
typedef struct {
    canvas2d_font_handle_t font; /*!< DFN1 or vector font, or NULL for the built-in ASCII font */
    int font_size;               /*!< Built-in font height in [CANVAS2D_FONT_MIN_SIZE, CANVAS2D_FONT_MAX_SIZE], or
                                      vector font pixel height (ascender to descender) in
                                      [CANVAS2D_FONT_MIN_SIZE, CANVAS2D_FONT_VECTOR_MAX_SIZE];
                                      ignored for DFN1 fonts, which use their stored size */
    canvas2d_color_t color;      /*!< Text color */
} canvas2d_text_options_t;

/**
 * @brief Load a DFN1 bitmap font or a TrueType/OpenType vector font from a file
 *
 *        DFN1 little-endian header: magic[4], ascent:i16, descent:i16, default_advance:i16,
 *        reserved:u16, count:u32, fallback:u32. Each sorted glyph record contains:
 *        codepoint:u32, bitmap_offset:u32, advance:i16, x_offset:i16, y_offset:i16,
 *        width:u16, height:u16, followed by tightly packed row-aligned MSB-first 1bpp bitmaps.
 *
 *        A vector font (.ttf, .otf or the first face of a .ttc, at most 16 MiB) is read into memory and
 *        rendered anti-aliased at any supported size with pair kerning; unmapped codepoints draw the font's
 *        missing-glyph shape. Outlines are parsed without bounds checks, so load only trusted font files.
 *
 * @param[in]  path      Filesystem path to the font file
 * @param[out] ret_font  Loaded font handle
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   path or ret_font is NULL
 *       - ESP_ERR_NOT_FOUND     Font file could not be opened
 *       - ESP_ERR_INVALID_SIZE  Unknown format, invalid DFN1 header, file size, glyph record, or fallback
 *                               codepoint, or an unreadable vector font
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t canvas2d_font_create(const char *path, canvas2d_font_handle_t *ret_font);

/**
 * @brief Create a DFN1 bitmap font or TrueType/OpenType vector font borrowing an immutable buffer
 *
 *        Zero-copy: the caller keeps data alive and unmodified until canvas2d_font_delete() returns.
 *        Format rules and limits match canvas2d_font_create().
 *
 * @param[in]  data      Immutable font file bytes
 * @param[in]  size      Buffer length in bytes
 * @param[out] ret_font  Loaded font handle
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   data or ret_font is NULL
 *       - ESP_ERR_INVALID_SIZE  Unknown format, invalid DFN1 header, buffer size, glyph record, or fallback
 *                               codepoint, or an unreadable vector font
 *       - ESP_ERR_NO_MEM        Out of memory
 */
esp_err_t canvas2d_font_create_memory(const uint8_t *data, size_t size, canvas2d_font_handle_t *ret_font);

/**
 * @brief Release a loaded font
 *
 * @param[in] font  Font handle, NULL is ignored
 */
void canvas2d_font_delete(canvas2d_font_handle_t font);

/**
 * @brief Measure the layout box of UTF-8 text in pixels
 *
 *        `\n` starts a new line, `\r` returns to the line start and `\t` advances four space widths.
 *
 * @param[in]  text     UTF-8 text buffer
 * @param[in]  length   Text length in bytes
 * @param[in]  options  Font and sizing options
 * @param[out] width    Widest line advance
 * @param[out] height   Line count times line height; 0 for empty text
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, invalid UTF-8 sequence, or font_size out of range
 *       - ESP_ERR_NOT_SUPPORTED  No custom font provided and no built-in font enabled
 *       - ESP_ERR_NOT_FOUND      A codepoint has no glyph in the selected bitmap font
 *       - ESP_ERR_INVALID_SIZE   Layout overflows int
 *       - ESP_ERR_NO_MEM         Out of memory for a vector glyph
 */
esp_err_t canvas2d_text_measure(const char *text, size_t length, const canvas2d_text_options_t *options, int *width,
                                int *height);

/**
 * @brief Get the vertical metrics of a font at the given options
 *
 *        The built-in font has no stored baseline; its ascent is a fixed fraction of the line height.
 *
 * @param[in]  options      Font and sizing options
 * @param[out] ascent       Distance from the layout box top to the alphabetic baseline in pixels
 * @param[out] line_height  Distance between consecutive line tops in pixels
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument or font_size out of range
 *       - ESP_ERR_NOT_SUPPORTED  No custom font provided and no built-in font enabled
 *       - ESP_ERR_NO_MEM         Out of memory for a vector glyph
 */
esp_err_t canvas2d_text_metrics(const canvas2d_text_options_t *options, int *ascent, int *line_height);

/**
 * @brief Find how much of the first line of UTF-8 text fits within a width
 *
 *        Scanning stops before the first `\n`; `\r` and `\t` behave as in canvas2d_text_measure().
 *
 * @param[in]  text        UTF-8 text buffer
 * @param[in]  length      Text length in bytes
 * @param[in]  options     Font and sizing options
 * @param[in]  max_width   Available width in pixels
 * @param[out] fit_length  Bytes of the longest prefix of whole codepoints whose layout width is at most max_width
 * @param[out] fit_width   Layout width of that prefix
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, invalid UTF-8 sequence, or font_size out of range
 *       - ESP_ERR_NOT_SUPPORTED  No custom font provided and no built-in font enabled
 *       - ESP_ERR_NOT_FOUND      A codepoint has no glyph in the selected bitmap font
 *       - ESP_ERR_NO_MEM         Out of memory for a vector glyph
 */
esp_err_t canvas2d_text_fit(const char *text, size_t length, const canvas2d_text_options_t *options, int max_width,
                            size_t *fit_length, int *fit_width);

/**
 * @brief Draw UTF-8 text with its layout box at (x, y), rounded to whole pixels
 *
 *        The built-in font is area-sampled to font_size; vector glyphs are rasterized at font_size. All
 *        codepoints are validated before drawing. Under a rotating, mirroring or non-uniform transform, vector
 *        glyph contours are laid out in user units at font_size without pixel rounding and filled through the
 *        transform.
 *
 * @param[in] handle   Canvas handle
 * @param[in] x        Left edge of the layout box
 * @param[in] y        Top edge of the layout box
 * @param[in] text     UTF-8 text buffer
 * @param[in] length   Text length in bytes
 * @param[in] options  Font, sizing and color options
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    NULL argument, non-finite position, invalid UTF-8, or font_size out of range
 *       - ESP_ERR_NOT_SUPPORTED  No custom font provided and no built-in font enabled, or a bitmap font under a
 *                                transform that is not a translation plus a positive uniform scale
 *       - ESP_ERR_NOT_FOUND      A codepoint has no glyph in the selected bitmap font
 *       - ESP_ERR_INVALID_SIZE   Layout overflows int
 *       - ESP_ERR_NO_MEM         Out of memory for a vector glyph or its outline
 */
esp_err_t canvas2d_text_draw(canvas2d_handle_t handle, float x, float y, const char *text, size_t length,
                             const canvas2d_text_options_t *options);

#ifdef __cplusplus
}
#endif
