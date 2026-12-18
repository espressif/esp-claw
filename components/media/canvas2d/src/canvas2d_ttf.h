/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "canvas2d_priv.h"

/* TrueType/OpenType outlines rasterized to cached 8-bit coverage glyphs. Not thread-safe. */
typedef struct c2d_ttf_t c2d_ttf_t;

typedef struct {
    const uint8_t *coverage; /* width * height bytes, valid until the next c2d_ttf_glyph() call */
    int width, height;
    int x_offset;            /* left edge relative to the pen position */
    int y_offset;            /* top edge relative to the baseline, negative above it */
    int32_t advance64;       /* horizontal advance in 1/64 pixels */
    int glyph;               /* glyph index for kerning */
} c2d_ttf_glyph_t;

/* True when data starts with a TrueType, OpenType or collection signature. */
bool c2d_ttf_is_font(const uint8_t *data, size_t size);

/* Take ownership of a heap buffer holding a font file; it is freed with the font, also on failure. */
esp_err_t c2d_ttf_create(uint8_t *data, size_t size, c2d_ttf_t **ret_font);

void c2d_ttf_delete(c2d_ttf_t *font);

/* Baseline distance from the line top and line height, in pixels, at a pixel size. */
void c2d_ttf_metrics(c2d_ttf_t *font, int size, int *ascent, int *line_height);

/* Rasterize or look up a glyph; unmapped codepoints use the font's missing-glyph outline. */
esp_err_t c2d_ttf_glyph(c2d_ttf_t *font, uint32_t codepoint, int size, c2d_ttf_glyph_t *glyph);

/* Glyph index and horizontal advance in 1/64 pixels at a pixel size, without rasterizing the glyph. */
void c2d_ttf_advance(c2d_ttf_t *font, uint32_t codepoint, int size, int *glyph, int32_t *advance64);

/* Append a glyph's contours at a pixel size, its pen at (x, baseline), to an outline builder. */
esp_err_t c2d_ttf_outline(c2d_ttf_t *font, int glyph, int size, float x, float baseline, c2d_outline_t *o);

/* Pair kerning adjustment between two glyph indices, in 1/64 pixels. */
int32_t c2d_ttf_kerning64(c2d_ttf_t *font, int left, int right, int size);
