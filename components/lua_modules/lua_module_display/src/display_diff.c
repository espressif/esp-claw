/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "display_diff.h"

#include <stdbool.h>

#define DIFF_BAND_ROWS 8 /* rows summarized by one changed box; fewer gives tighter boxes but more merging */
#define DIFF_WORD_BYTES sizeof(uint32_t)
#define DIFF_WORD_MASK (DIFF_WORD_BYTES - 1)
#define DIFF_BLOCK_WORDS 4 /* words compared per iteration of the fast loop */
#define DIFF_BLOCK_BYTES (DIFF_BLOCK_WORDS * DIFF_WORD_BYTES)

/* Framebuffers are compared as aligned words; may_alias keeps word reads of byte pixel storage well defined. */
typedef uint32_t __attribute__((may_alias)) diff_word_t;

/* Both addresses must be word aligned. */
static inline __attribute__((always_inline)) bool words_equal(const uint8_t *a, const uint8_t *b, size_t words)
{
    const diff_word_t *wa = (const diff_word_t *)a, *wb = (const diff_word_t *)b;
    uint32_t delta = 0;
    for (size_t i = 0; i < words; ++i) {
        delta |= wa[i] ^ wb[i];
    }
    return delta == 0;
}

/* Index of the first differing byte in [from, to), or to. Both rows share alignment, so words load aligned. */
static size_t first_diff(const uint8_t *a, const uint8_t *b, size_t from, size_t to)
{
    size_t i = from;
    while (i < to && ((uintptr_t)(a + i) & DIFF_WORD_MASK)) {
        if (a[i] != b[i]) {
            return i;
        }
        ++i;
    }
    while (i + DIFF_BLOCK_BYTES <= to && words_equal(a + i, b + i, DIFF_BLOCK_WORDS)) {
        i += DIFF_BLOCK_BYTES;
    }
    while (i + DIFF_WORD_BYTES <= to && words_equal(a + i, b + i, 1)) {
        i += DIFF_WORD_BYTES;
    }
    while (i < to && a[i] == b[i]) {
        ++i;
    }
    return i;
}

/* One past the last differing byte in [from, to), or from. */
static size_t last_diff(const uint8_t *a, const uint8_t *b, size_t from, size_t to)
{
    size_t i = to;
    while (i > from && ((uintptr_t)(a + i) & DIFF_WORD_MASK)) {
        if (a[i - 1] != b[i - 1]) {
            return i;
        }
        --i;
    }
    while (i >= from + DIFF_BLOCK_BYTES && words_equal(a + i - DIFF_BLOCK_BYTES, b + i - DIFF_BLOCK_BYTES, DIFF_BLOCK_WORDS)) {
        i -= DIFF_BLOCK_BYTES;
    }
    while (i >= from + DIFF_WORD_BYTES && words_equal(a + i - DIFF_WORD_BYTES, b + i - DIFF_WORD_BYTES, 1)) {
        i -= DIFF_WORD_BYTES;
    }
    while (i > from && a[i - 1] == b[i - 1]) {
        --i;
    }
    return i;
}

static void diff_rect(const display_diff_frames_t *frames, const display_dirty_rect_t *rect, display_dirty_region_t *changed)
{
    const size_t bpp = frames->bytes_per_pixel;
    const size_t from = (size_t)rect->x * bpp, to = from + (size_t)rect->width * bpp;
    for (int band = rect->y; band < rect->y + rect->height; band += DIFF_BAND_ROWS) {
        int band_end = band + DIFF_BAND_ROWS < rect->y + rect->height ? band + DIFF_BAND_ROWS : rect->y + rect->height;
        size_t left = to, right = from;
        int top = -1, bottom = -1;
        for (int y = band; y < band_end; ++y) {
            const uint8_t *a = frames->draw + (size_t)y * frames->stride;
            const uint8_t *b = frames->visible + (size_t)y * frames->stride;
            size_t first = first_diff(a, b, from, to);
            if (first == to) {
                continue;
            }
            size_t last = last_diff(a, b, first, to);
            left = first < left ? first : left;
            right = last > right ? last : right;
            top = top < 0 ? y : top;
            bottom = y;
        }
        if (top >= 0) {
            int x0 = (int)(left / bpp), x1 = (int)((right + bpp - 1) / bpp);
            display_dirty_mark(changed, x0, top, x1 - x0, bottom - top + 1);
        }
    }
}

void display_diff_region(const display_diff_frames_t *frames, const display_dirty_region_t *dirty,
                         display_dirty_region_t *changed)
{
    display_dirty_clear(changed);
    for (size_t i = 0; i < dirty->count; ++i) {
        diff_rect(frames, &dirty->rects[i], changed);
    }
}
