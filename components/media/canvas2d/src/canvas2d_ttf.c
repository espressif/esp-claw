/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_ttf.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "canvas2d_path.h"
#include "canvas2d_priv.h"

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
#define TTF_CURVE_MAX_SEGMENTS 64

typedef struct {
    c2d_edge_t *edges;
    size_t count;
    size_t capacity;
    float width;
    float height;
    float sx, sy, px, py;
    bool open;
    esp_err_t err;
} ttf_edge_builder_t;

static void builder_edge_to(ttf_edge_builder_t *b, float x, float y)
{
    if (b->err == ESP_OK) {
        b->err = c2d_raster_clip_edge(&b->edges, &b->count, &b->capacity,
                                      0.0f, 0.0f, b->width, b->height,
                                      b->px, b->py, x, y);
    }
    b->px = x;
    b->py = y;
}

static void builder_close(ttf_edge_builder_t *b)
{
    if (b->open) {
        builder_edge_to(b, b->sx, b->sy);
        b->open = false;
    }
}

static int ttf_curve_segments(float deviation)
{
    float n = ceilf(sqrtf(deviation / CANVAS2D_PATH_TOLERANCE));
    return n < 1 ? 1 : n > TTF_CURVE_MAX_SEGMENTS ? TTF_CURVE_MAX_SEGMENTS : (int)n;
}

/* Rasterize a glyph using canvas2d's own edge rasterizer so stbtt's rasterizer is dead-stripped. */
static esp_err_t rasterize_glyph(const stbtt_fontinfo *info, int glyph, float scale,
                                 int x0, int y0, int width, int height, uint8_t *coverage)
{
    stbtt_vertex *v = NULL;
    int count = stbtt_GetGlyphShape(info, glyph, &v);
    if (count <= 0) {
        memset(coverage, 0, (size_t)width * (size_t)height);
        return stbtt_IsGlyphEmpty(info, glyph) ? ESP_OK : ESP_ERR_NO_MEM;
    }
    ttf_edge_builder_t b = {
        .width = (float)width, .height = (float)height, .err = ESP_OK,
    };
    float ox = (float)x0, oy = (float)y0;
    for (int i = 0; i < count && b.err == ESP_OK; ++i) {
        const stbtt_vertex *p = &v[i];
        float px = p->x * scale - ox, py = -p->y * scale - oy;
        if (p->type == STBTT_vmove) {
            builder_close(&b);
            b.sx = b.px = px;
            b.sy = b.py = py;
            b.open = true;
        } else if (p->type == STBTT_vline && b.open) {
            builder_edge_to(&b, px, py);
        } else if (p->type == STBTT_vcurve && b.open) {
            float x0c = b.px, y0c = b.py;
            float cx = p->cx * scale - ox, cy = -p->cy * scale - oy;
            float ddx = x0c - 2.0f * cx + px, ddy = y0c - 2.0f * cy + py;
            int n = ttf_curve_segments(sqrtf(ddx * ddx + ddy * ddy) * 0.25f);
            for (int s = 1; s <= n && b.err == ESP_OK; ++s) {
                float t = (float)s / n, u = 1.0f - t;
                builder_edge_to(&b, u * u * x0c + 2.0f * u * t * cx + t * t * px,
                                u * u * y0c + 2.0f * u * t * cy + t * t * py);
            }
        } else if (p->type == STBTT_vcubic && b.open) {
            float x0c = b.px, y0c = b.py;
            float c1x = p->cx * scale - ox, c1y = -p->cy * scale - oy;
            float c2x = p->cx1 * scale - ox, c2y = -p->cy1 * scale - oy;
            float ax = x0c - 2.0f * c1x + c2x, ay = y0c - 2.0f * c1y + c2y;
            float bx = c1x - 2.0f * c2x + px, by = c1y - 2.0f * c2y + py;
            int n = ttf_curve_segments(c2d_maxf(sqrtf(ax * ax + ay * ay), sqrtf(bx * bx + by * by)) * 0.75f);
            for (int s = 1; s <= n && b.err == ESP_OK; ++s) {
                float t = (float)s / n, u = 1.0f - t;
                float w0 = u * u * u, w1 = 3.0f * u * u * t, w2 = 3.0f * u * t * t, w3 = t * t * t;
                builder_edge_to(&b, w0 * x0c + w1 * c1x + w2 * c2x + w3 * px,
                                w0 * y0c + w1 * c1y + w2 * c2y + w3 * py);
            }
        }
    }
    builder_close(&b);
    stbtt_FreeShape(info, v);
    esp_err_t err = b.err;
    if (err == ESP_OK) {
        err = c2d_raster_alpha(b.edges, b.count, width, height, coverage);
    }
    free(b.edges);
    b.edges = NULL;
    return err;
}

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
    int index, ix0 = 0, iy0 = 0, ix1 = 0, iy1 = 0;
    int32_t advance64;
    c2d_ttf_advance(font, codepoint, size, &index, &advance64);
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    if (stbtt_GetGlyphBox(&font->info, index, &ix0, &iy0, &ix1, &iy1)) {
        x0 = (int)floorf((float)ix0 * scale);
        y0 = (int)floorf(-(float)iy1 * scale);
        x1 = (int)ceilf((float)ix1 * scale);
        y1 = (int)ceilf(-(float)iy0 * scale);
    }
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
        esp_err_t err = rasterize_glyph(&font->info, index, scale, x0, y0, width, height, e->coverage);
        if (err != ESP_OK) {
            free(e);
            e = NULL;
            return err;
        }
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
