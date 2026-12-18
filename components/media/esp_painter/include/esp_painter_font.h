/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Fixed-width 1bpp MSB-first ASCII bitmap font descriptor
 *
 *        Glyph bitmaps cover printable ASCII codepoints 32..126 in row-major order,
 *        padded to whole bytes per row.
 */
typedef struct {
    const uint8_t *bitmap; /*!< Pointer to packed glyph bitmap array */
    uint16_t width;        /*!< Glyph width in pixels */
    uint16_t height;       /*!< Glyph height in pixels */
} esp_painter_basic_font_t;

/**
 * @brief Declare an external built-in basic font symbol
 */
#define esp_painter_FONT_DECLARE(font_name) extern const esp_painter_basic_font_t font_name

#if CONFIG_ESP_PAINTER_BASIC_FONT_12
/**
 * @brief Built-in 12 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_12);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_16
/**
 * @brief Built-in 16 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_16);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_20
/**
 * @brief Built-in 20 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_20);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_24
/**
 * @brief Built-in 24 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_24);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_28
/**
 * @brief Built-in 28 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_28);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_32
/**
 * @brief Built-in 32 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_32);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_36
/**
 * @brief Built-in 36 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_36);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_40
/**
 * @brief Built-in 40 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_40);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_44
/**
 * @brief Built-in 44 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_44);
#endif

#if CONFIG_ESP_PAINTER_BASIC_FONT_48
/**
 * @brief Built-in 48 px tall ASCII bitmap font
 */
esp_painter_FONT_DECLARE(esp_painter_basic_font_48);
#endif

#ifdef __cplusplus
}
#endif
