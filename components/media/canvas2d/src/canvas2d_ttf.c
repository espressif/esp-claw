/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_ttf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb_truetype.h"
#pragma GCC diagnostic pop

#define CACHE_BUCKETS 128
/* Coverage bytes kept per font before the least recently used glyphs are evicted. */
#define CACHE_BUDGET (96 * 1024)

typedef struct glyph_entry {
    struct glyph_entry *next;
    uint32_t codepoint, stamp;
    uint16_t size;
    c2d_ttf_glyph_t glyph;
    uint8_t coverage[];
} glyph_entry_t;

struct c2d_ttf_t {
    stbtt_fontinfo info;
    uint8_t *data;
    glyph_entry_t *buckets[CACHE_BUCKETS];
    size_t cached_bytes;
    uint32_t clock;
};

bool c2d_ttf_is_font(const uint8_t *data, size_t size)
{
    static const uint8_t truetype[4] = {0, 1, 0, 0};
    return size >= 4 && (!memcmp(data, truetype, 4) || !memcmp(data, "true", 4) || !memcmp(data, "OTTO", 4) ||
                         !memcmp(data, "ttcf", 4));
}

esp_err_t c2d_ttf_create(uint8_t *data, size_t size, c2d_ttf_t **ret_font)
{
    *ret_font = NULL;
    if (!c2d_ttf_is_font(data, size) || size > INT32_MAX) {
        free(data);
        return ESP_ERR_INVALID_SIZE;
    }
    c2d_ttf_t *font = calloc(1, sizeof(*font));
    if (!font) {
        free(data);
        return ESP_ERR_NO_MEM;
    }
    font->data = data;
    int offset = stbtt_GetFontOffsetForIndex(data, 0);
    if (offset < 0 || (size_t)offset >= size || !stbtt_InitFont(&font->info, data, offset)) {
        c2d_ttf_delete(font);
        return ESP_ERR_INVALID_SIZE;
    }
    *ret_font = font;
    return ESP_OK;
}

void c2d_ttf_delete(c2d_ttf_t *font)
{
    if (!font) {
        return;
    }
    for (int i = 0; i < CACHE_BUCKETS; ++i) {
        for (glyph_entry_t *e = font->buckets[i]; e;) {
            glyph_entry_t *next = e->next;
            free(e);
            e = next;
        }
    }
    free(font->data);
    free(font);
}

static float scale_for(c2d_ttf_t *font, int size)
{
    return stbtt_ScaleForPixelHeight(&font->info, (float)size);
}

void c2d_ttf_metrics(c2d_ttf_t *font, int size, int *ascent, int *line_height)
{
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&font->info, &asc, &desc, &gap);
    float scale = scale_for(font, size);
    *ascent = (int)ceilf((float)asc * scale);
    *line_height = (int)ceilf((float)(asc - desc + gap) * scale);
    *line_height = *line_height < 1 ? 1 : *line_height;
}

static unsigned bucket_of(uint32_t codepoint, int size)
{
    return (codepoint * 31U + (unsigned)size) % CACHE_BUCKETS;
}

/* Drop least recently used glyphs until incoming bytes fit the budget. */
static void evict(c2d_ttf_t *font, size_t incoming)
{
    while (font->cached_bytes && font->cached_bytes + incoming > CACHE_BUDGET) {
        glyph_entry_t **oldest = NULL;
        for (int i = 0; i < CACHE_BUCKETS; ++i) {
            for (glyph_entry_t **link = &font->buckets[i]; *link; link = &(*link)->next) {
                if (!oldest || (*link)->stamp < (*oldest)->stamp) {
                    oldest = link;
                }
            }
        }
        glyph_entry_t *victim = *oldest;
        *oldest = victim->next;
        font->cached_bytes -= (size_t)victim->glyph.width * (size_t)victim->glyph.height;
        free(victim);
    }
}

esp_err_t c2d_ttf_glyph(c2d_ttf_t *font, uint32_t codepoint, int size, c2d_ttf_glyph_t *glyph)
{
    unsigned bucket = bucket_of(codepoint, size);
    for (glyph_entry_t *e = font->buckets[bucket]; e; e = e->next) {
        if (e->codepoint == codepoint && e->size == size) {
            e->stamp = ++font->clock;
            *glyph = e->glyph;
            return ESP_OK;
        }
    }
    float scale = scale_for(font, size);
    int index, x0, y0, x1, y1;
    int32_t advance64;
    c2d_ttf_advance(font, codepoint, size, &index, &advance64);
    stbtt_GetGlyphBitmapBox(&font->info, index, scale, scale, &x0, &y0, &x1, &y1);
    int width = x1 > x0 ? x1 - x0 : 0, height = y1 > y0 ? y1 - y0 : 0;
    if (!width || !height) {
        width = height = 0;
    }
    size_t bytes = (size_t)width * (size_t)height;
    evict(font, bytes);
    glyph_entry_t *e = malloc(sizeof(*e) + bytes);
    if (!e) {
        return ESP_ERR_NO_MEM;
    }
    e->codepoint = codepoint;
    e->size = (uint16_t)size;
    e->stamp = ++font->clock;
    e->glyph = (c2d_ttf_glyph_t) {
        .coverage = e->coverage, .width = width, .height = height, .x_offset = x0, .y_offset = y0,
        .advance64 = advance64, .glyph = index,
    };
    if (bytes) {
        stbtt_MakeGlyphBitmap(&font->info, e->coverage, width, height, width, scale, scale, index);
    }
    e->next = font->buckets[bucket];
    font->buckets[bucket] = e;
    font->cached_bytes += bytes;
    *glyph = e->glyph;
    return ESP_OK;
}

void c2d_ttf_advance(c2d_ttf_t *font, uint32_t codepoint, int size, int *glyph, int32_t *advance64)
{
    int index = stbtt_FindGlyphIndex(&font->info, (int)codepoint), advance, lsb;
    stbtt_GetGlyphHMetrics(&font->info, index, &advance, &lsb);
    *glyph = index;
    *advance64 = (int32_t)lroundf((float)advance * scale_for(font, size) * 64.0f);
}

esp_err_t c2d_ttf_outline(c2d_ttf_t *font, int glyph, int size, float x, float baseline, c2d_outline_t *o)
{
    stbtt_vertex *v = NULL;
    int count = stbtt_GetGlyphShape(&font->info, glyph, &v);
    if (count <= 0) {
        return stbtt_IsGlyphEmpty(&font->info, glyph) ? ESP_OK : ESP_ERR_NO_MEM;
    }
    /* Font units grow upward from the baseline; user space grows downward. */
    float k = scale_for(font, size);
    for (int i = 0; i < count; ++i) {
        const stbtt_vertex *p = &v[i];
        float px = x + p->x * k, py = baseline - p->y * k;
        if (p->type == STBTT_vmove) {
            c2d_outline_move_to(o, px, py);
        } else if (p->type == STBTT_vline) {
            c2d_outline_line_to(o, px, py);
        } else if (p->type == STBTT_vcurve) {
            c2d_outline_quad_to(o, x + p->cx * k, baseline - p->cy * k, px, py);
        } else if (p->type == STBTT_vcubic) {
            c2d_outline_cubic_to(o, x + p->cx * k, baseline - p->cy * k, x + p->cx1 * k, baseline - p->cy1 * k, px, py);
        }
    }
    c2d_outline_close(o);
    stbtt_FreeShape(&font->info, v);
    return o->err;
}

int32_t c2d_ttf_kerning64(c2d_ttf_t *font, int left, int right, int size)
{
    int kern = stbtt_GetGlyphKernAdvance(&font->info, left, right);
    return kern ? (int32_t)lroundf((float)kern * scale_for(font, size) * 64.0f) : 0;
}
