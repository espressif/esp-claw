/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "canvas2d_text.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "canvas2d_priv.h"
#include "canvas2d_ttf.h"
#include "esp_log.h"
#include "esp_painter_font.h"

#define FONT_HEADER_SIZE 20
#define FONT_RECORD_SIZE 18
#define FONT_MAX_GLYPHS 4096
#define FONT_MAX_BYTES (1024 * 1024)
#define FONT_VECTOR_MAX_BYTES (16 * 1024 * 1024)
#define FONT_MAGIC_SIZE 4
#define FONT_NO_FALLBACK UINT32_MAX
#define TAB_SPACES 4
#define BUILTIN_MAX_WIDTH 32 /* one glyph row fits a uint32_t */
/* The built-in ASCII font sits its baseline about four fifths down the cell. */
#define BUILTIN_ASCENT_NUM 4
#define BUILTIN_ASCENT_DEN 5
#define FIXED_ONE 64         /* layout advances are in 1/64 pixels */

static const char *TAG = "canvas2d_text";

struct canvas2d_font_t {
    c2d_ttf_t *ttf;         /* vector outlines, or NULL for a DFN1 bitmap font */
    void *owned_data;       /* heap buffer owned by file-loaded fonts, or NULL when borrowed */
    const uint8_t *records; /* DFN1 glyph record table */
    const uint8_t *bitmaps; /* DFN1 packed 1bpp glyph bitmaps */
    int16_t ascent, descent, default_advance;
    uint32_t count, fallback;
    size_t bitmap_size;
};

typedef struct {
    const esp_painter_basic_font_t *builtin;
    canvas2d_font_handle_t custom;
    int size;          /* vector font pixel size */
    int width, height; /* scaled built-in cell, or custom default advance and line height */
    int ascent;        /* baseline below the line top */
    int32_t tab_advance64;
} font_view_t;

typedef struct {
    const uint8_t *bitmap;
    bool coverage8; /* bitmap holds one coverage byte per pixel instead of 1bpp rows */
    int source_width, source_height;
    int width, height;
    int x_offset, top_offset;
    int32_t advance64;
    int glyph;      /* vector glyph index for kerning */
} glyph_view_t;

static uint16_t read16(const uint8_t *p)
{
    return p[0] | ((uint16_t)p[1] << 8);
}

static int16_t read_s16(const uint8_t *p)
{
    return (int16_t)read16(p);
}

static uint32_t read32(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool valid_codepoint(uint32_t cp)
{
    return cp <= 0x10FFFF && (cp < 0xD800 || cp > 0xDFFF);
}

static const uint8_t *find_record(canvas2d_font_handle_t font, uint32_t cp)
{
    uint32_t lo = 0, hi = font->count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const uint8_t *record = font->records + mid * FONT_RECORD_SIZE;
        uint32_t code = read32(record);
        if (code == cp) {
            return record;
        }
        if (code < cp) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return NULL;
}

esp_err_t canvas2d_font_create_memory(const uint8_t *data, size_t size, canvas2d_font_handle_t *ret_font)
{
    if (!data || !ret_font) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_font = NULL;
    if (size >= FONT_MAGIC_SIZE && c2d_ttf_is_font(data, size)) {
        if (size > FONT_VECTOR_MAX_BYTES) {
            return ESP_ERR_INVALID_SIZE;
        }
        canvas2d_font_handle_t font = calloc(1, sizeof(*font));
        if (!font) {
            return ESP_ERR_NO_MEM;
        }
        esp_err_t err = c2d_ttf_create(data, size, &font->ttf);
        if (err != ESP_OK) {
            free(font);
            font = NULL;
            return err;
        }
        *ret_font = font;
        return ESP_OK;
    }
    if (size < FONT_HEADER_SIZE || size > FONT_MAX_BYTES || memcmp(data, "DFN1", FONT_MAGIC_SIZE)) {
        return ESP_ERR_INVALID_SIZE;
    }
    int ascent = read_s16(data + 4), descent = read_s16(data + 6), default_advance = read_s16(data + 8);
    uint32_t count = read32(data + 12), fallback = read32(data + 16);
    if (read16(data + 10) != 0 || ascent < 0 || descent < 0 || ascent + descent < 1 ||
            ascent + descent > CANVAS2D_FONT_MAX_SIZE || default_advance < 1 || default_advance > CANVAS2D_FONT_MAX_SIZE ||
            !count || count > FONT_MAX_GLYPHS || (fallback != FONT_NO_FALLBACK && !valid_codepoint(fallback))) {
        return ESP_ERR_INVALID_SIZE;
    }
    size_t index_size = (size_t)count * FONT_RECORD_SIZE;
    size_t payload_size = size - FONT_HEADER_SIZE;
    if (payload_size < index_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    canvas2d_font_handle_t font = calloc(1, sizeof(*font));
    if (!font) {
        return ESP_ERR_NO_MEM;
    }
    font->records = data + FONT_HEADER_SIZE;
    font->bitmaps = font->records + index_size;
    font->ascent = ascent;
    font->descent = descent;
    font->default_advance = default_advance;
    font->count = count;
    font->fallback = fallback;
    font->bitmap_size = payload_size - index_size;
    size_t bitmap_offset = 0;
    uint32_t previous = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *record = font->records + i * FONT_RECORD_SIZE;
        uint32_t cp = read32(record), offset = read32(record + 4);
        int advance = read_s16(record + 8), x_offset = read_s16(record + 10), y_offset = read_s16(record + 12);
        unsigned width = read16(record + 14), height = read16(record + 16);
        size_t glyph_size = ((width + 7) / 8) * height;
        bool valid_box = ((!width && !height) || (width && height && width <= CANVAS2D_FONT_MAX_SIZE &&
                                                  height <= CANVAS2D_FONT_MAX_SIZE)) &&
                         x_offset >= -CANVAS2D_FONT_MAX_SIZE && x_offset <= CANVAS2D_FONT_MAX_SIZE &&
                         y_offset >= -descent && y_offset + (int)height <= ascent;
        if (!valid_codepoint(cp) || (i && cp <= previous) || offset != bitmap_offset || advance < 0 ||
                advance > CANVAS2D_FONT_MAX_SIZE || !valid_box || bitmap_offset > font->bitmap_size ||
                glyph_size > font->bitmap_size - bitmap_offset) {
            ESP_LOGE(TAG, "invalid glyph record: %" PRIu32, i);
            free(font);
            font = NULL;
            return ESP_ERR_INVALID_SIZE;
        }
        bitmap_offset += glyph_size;
        previous = cp;
    }
    if (bitmap_offset != font->bitmap_size || (fallback != FONT_NO_FALLBACK && !find_record(font, fallback))) {
        free(font);
        font = NULL;
        return ESP_ERR_INVALID_SIZE;
    }
    *ret_font = font;
    return ESP_OK;
}

esp_err_t canvas2d_font_create(const char *path, canvas2d_font_handle_t *ret_font)
{
    if (!path || !ret_font) {
        return ESP_ERR_INVALID_ARG;
    }
    *ret_font = NULL;
    FILE *file = fopen(path, "rb");
    if (!file) {
        ESP_LOGE(TAG, "font open failed: %s", path);
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t err = ESP_ERR_INVALID_SIZE;
    uint8_t *buf = NULL;
    canvas2d_font_handle_t font = NULL;
    uint8_t header[FONT_HEADER_SIZE];
    size_t header_bytes = fread(header, 1, sizeof(header), file);
    long min_bytes = 0;
    long max_bytes = 0;
    if (header_bytes >= FONT_MAGIC_SIZE && c2d_ttf_is_font(header, header_bytes)) {
        min_bytes = FONT_MAGIC_SIZE;
        max_bytes = FONT_VECTOR_MAX_BYTES;
    } else if (header_bytes == sizeof(header) && !memcmp(header, "DFN1", FONT_MAGIC_SIZE)) {
        min_bytes = FONT_HEADER_SIZE;
        max_bytes = FONT_MAX_BYTES;
    } else {
        goto done;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        goto done;
    }
    long file_size = ftell(file);
    if (file_size < min_bytes || file_size > max_bytes || fseek(file, 0, SEEK_SET) != 0) {
        goto done;
    }
    buf = malloc((size_t)file_size);
    if (!buf) {
        err = ESP_ERR_NO_MEM;
        goto done;
    }
    if (fread(buf, 1, (size_t)file_size, file) != (size_t)file_size || fgetc(file) != EOF || ferror(file)) {
        goto done;
    }
    err = canvas2d_font_create_memory(buf, (size_t)file_size, &font);
    if (err == ESP_OK) {
        font->owned_data = buf;
        buf = NULL;
    }
done:
    fclose(file);
    if (err != ESP_OK) {
        free(buf);
        buf = NULL;
        ESP_LOGE(TAG, "font load failed: %s", esp_err_to_name(err));
    } else {
        *ret_font = font;
    }
    return err;
}

void canvas2d_font_delete(canvas2d_font_handle_t font)
{
    if (!font) {
        return;
    }
    c2d_ttf_delete(font->ttf);
    font->ttf = NULL;
    free(font->owned_data);
    font->owned_data = NULL;
    free(font);
}

static const esp_painter_basic_font_t *builtin_font(void)
{
#if CONFIG_ESP_PAINTER_BASIC_FONT_24
    return &esp_painter_basic_font_24;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_20
    return &esp_painter_basic_font_20;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_16
    return &esp_painter_basic_font_16;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_12
    return &esp_painter_basic_font_12;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_28
    return &esp_painter_basic_font_28;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_32
    return &esp_painter_basic_font_32;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_36
    return &esp_painter_basic_font_36;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_40
    return &esp_painter_basic_font_40;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_44
    return &esp_painter_basic_font_44;
#elif CONFIG_ESP_PAINTER_BASIC_FONT_48
    return &esp_painter_basic_font_48;
#else
    return NULL;
#endif
}

static esp_err_t font_view(const canvas2d_text_options_t *options, font_view_t *view)
{
    memset(view, 0, sizeof(*view));
    view->custom = options->font;
    view->builtin = options->font ? NULL : builtin_font();
    if (!view->custom && !view->builtin) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    if (view->custom && view->custom->ttf) {
        if (options->font_size < CANVAS2D_FONT_MIN_SIZE || options->font_size > CANVAS2D_FONT_VECTOR_MAX_SIZE) {
            return ESP_ERR_INVALID_ARG;
        }
        view->size = options->font_size;
        c2d_ttf_metrics(view->custom->ttf, view->size, &view->ascent, &view->height);
        c2d_ttf_glyph_t space;
        esp_err_t err = c2d_ttf_glyph(view->custom->ttf, ' ', view->size, &space);
        view->tab_advance64 = err == ESP_OK ? space.advance64 * TAB_SPACES : 0;
        return err;
    }
    if (view->custom) {
        view->ascent = view->custom->ascent;
        view->height = view->custom->ascent + view->custom->descent;
        view->width = view->custom->default_advance;
        const uint8_t *space = find_record(view->custom, ' ');
        view->tab_advance64 = (space ? read_s16(space + 8) : view->width) * TAB_SPACES * FIXED_ONE;
        return ESP_OK;
    }
    if (options->font_size < CANVAS2D_FONT_MIN_SIZE || options->font_size > CANVAS2D_FONT_MAX_SIZE) {
        return ESP_ERR_INVALID_ARG;
    }
    int sw = view->builtin->width, sh = view->builtin->height;
    view->height = options->font_size;
    view->ascent = (view->height * BUILTIN_ASCENT_NUM + BUILTIN_ASCENT_DEN / 2) / BUILTIN_ASCENT_DEN;
    view->width = (sw * view->height + sh / 2) / sh;
    view->width = view->width < 1 ? 1 : view->width;
    if (sw > BUILTIN_MAX_WIDTH || sh > CANVAS2D_FONT_MAX_SIZE || view->width > CANVAS2D_FONT_MAX_SIZE) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    view->tab_advance64 = view->width * TAB_SPACES * FIXED_ONE;
    return ESP_OK;
}

static esp_err_t glyph_view(const font_view_t *font, uint32_t cp, glyph_view_t *glyph)
{
    memset(glyph, 0, sizeof(*glyph));
    if (font->builtin) {
        if (cp < 32 || cp > 126) {
            return ESP_ERR_NOT_FOUND;
        }
        int sw = font->builtin->width, sh = font->builtin->height;
        glyph->bitmap = font->builtin->bitmap + (cp - 32) * ((sw + 7) / 8) * sh;
        glyph->source_width = sw;
        glyph->source_height = sh;
        glyph->width = font->width;
        glyph->height = font->height;
        glyph->advance64 = font->width * FIXED_ONE;
        return ESP_OK;
    }
    if (font->custom->ttf) {
        c2d_ttf_glyph_t g;
        esp_err_t err = c2d_ttf_glyph(font->custom->ttf, cp, font->size, &g);
        if (err == ESP_OK) {
            *glyph = (glyph_view_t) {
                .bitmap = g.coverage, .coverage8 = true, .source_width = g.width, .source_height = g.height,
                .width = g.width, .height = g.height, .x_offset = g.x_offset, .top_offset = font->ascent + g.y_offset,
                .advance64 = g.advance64, .glyph = g.glyph,
            };
        }
        return err;
    }
    const uint8_t *record = find_record(font->custom, cp);
    if (!record && font->custom->fallback != FONT_NO_FALLBACK) {
        record = find_record(font->custom, font->custom->fallback);
    }
    if (!record) {
        return ESP_ERR_NOT_FOUND;
    }
    unsigned width = read16(record + 14), height = read16(record + 16);
    glyph->bitmap = font->custom->bitmaps + read32(record + 4);
    glyph->source_width = glyph->width = width;
    glyph->source_height = glyph->height = height;
    glyph->x_offset = read_s16(record + 10);
    glyph->top_offset = font->custom->ascent - (read_s16(record + 12) + (int)height);
    glyph->advance64 = read_s16(record + 8) * FIXED_ONE;
    return ESP_OK;
}

static bool next_codepoint(const char *text, size_t length, size_t *offset, uint32_t *cp)
{
    uint8_t lead = (uint8_t)text[(*offset)++];
    if (lead < 0x80) {
        *cp = lead;
        return true;
    }
    int count;
    uint32_t minimum;
    if (lead >= 0xC2 && lead <= 0xDF) {
        count = 1;
        *cp = lead & 31;
        minimum = 0x80;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
        count = 2;
        *cp = lead & 15;
        minimum = 0x800;
    } else if (lead >= 0xF0 && lead <= 0xF4) {
        count = 3;
        *cp = lead & 7;
        minimum = 0x10000;
    } else {
        return false;
    }
    if (length - *offset < (size_t)count) {
        return false;
    }
    for (int i = 0; i < count; i++) {
        uint8_t ch = (uint8_t)text[(*offset)++];
        if ((ch & 0xC0) != 0x80) {
            return false;
        }
        *cp = (*cp << 6) | (ch & 63);
    }
    return *cp >= minimum && valid_codepoint(*cp);
}

static inline bool bit_at(const uint8_t *row, int x)
{
    return (row[x >> 3] & (0x80U >> (x & 7))) != 0;
}

/*
 * Box filter from a src-pixel axis onto a dst-pixel axis. Output pixel i spans [i * src, (i + 1) * src) in units
 * of 1 / dst source pixels; it covers source pixels first..first + count - 1, the outer two partially.
 */
typedef struct {
    uint32_t span; /* covered source columns as row bits */
    uint8_t first, count, head, tail;
} axis_tap_t;

/* Built-in glyphs all share one scale, so the filter taps are computed once per call. */
typedef struct {
    axis_tap_t cols[CANVAS2D_FONT_MAX_SIZE], rows[CANVAS2D_FONT_MAX_SIZE];
    int sw, dw, dh;
    uint32_t area;
} glyph_scale_t;

/* Source pixel x of a glyph row maps to bit 31 - x, matching the MSB-first bitmap layout. */
static inline uint32_t column_bit(int x)
{
    return 1U << (31 - x);
}

static uint32_t row_bits(const uint8_t *row, int bytes)
{
    uint32_t bits = 0;
    for (int i = 0; i < bytes; ++i) {
        bits |= (uint32_t)row[i] << (24 - 8 * i);
    }
    return bits;
}

static void build_taps(axis_tap_t *taps, int src, int dst)
{
    for (int i = 0; i < dst; ++i) {
        int a = i * src, b = a + src, first = a / dst, last = (b - 1) / dst;
        /* Only column taps use span; row taps may index past one glyph row's bits. */
        uint32_t span = 0;
        if (last < BUILTIN_MAX_WIDTH) {
            uint32_t tail_mask = last == BUILTIN_MAX_WIDTH - 1 ? 0 : UINT32_MAX >> (last + 1);
            span = (UINT32_MAX >> first) & ~tail_mask;
        }
        taps[i] = (axis_tap_t) {
            .span = span,
            .first = (uint8_t)first, .count = (uint8_t)(last - first + 1),
            .head = (uint8_t)((b < (first + 1) * dst ? b : (first + 1) * dst) - a),
            .tail = (uint8_t)(b - (a > last * dst ? a : last * dst)),
        };
    }
}

static inline uint32_t tap_weight(const axis_tap_t *t, int k, int dst)
{
    return k == 0 ? t->head : k == t->count - 1 ? t->tail : (uint32_t)dst;
}

/* Exact area coverage of output pixel (col, row); empty and fully inked source spans skip the weights. */
static uint8_t scaled_coverage(const uint32_t *bits, const glyph_scale_t *s, int col, int row)
{
    const axis_tap_t *tx = &s->cols[col], *ty = &s->rows[row];
    uint32_t sum = 0;
    for (int j = 0; j < ty->count; ++j) {
        uint32_t ink = bits[ty->first + j] & tx->span;
        uint32_t line = 0;
        if (ink == tx->span) {
            line = (uint32_t)s->sw;
        } else {
            for (int i = 0; ink; ++i) {
                uint32_t bit = column_bit(tx->first + i);
                if (ink & bit) {
                    line += tap_weight(tx, i, s->dw);
                    ink &= ~bit;
                }
            }
        }
        sum += line * tap_weight(ty, j, s->dh);
    }
    if (sum == 0 || sum == s->area) {
        return sum ? 255 : 0;
    }
    return (uint8_t)((sum * 255U + s->area / 2) / s->area);
}

static void draw_glyph(const c2d_blitter_t *b, const glyph_scale_t *scale, int x, int y, const glyph_view_t *g)
{
    const c2d_state_t *s = &b->canvas->state;
    if (!g->width || !g->height || x >= s->clip_x1 || y >= s->clip_y1 || x + g->width <= s->clip_x0 ||
            y + g->height <= s->clip_y0) {
        return;
    }
    bool scaled = g->width != g->source_width || g->height != g->source_height;
    int stride = (g->source_width + 7) / 8;
    int row0 = y < s->clip_y0 ? s->clip_y0 - y : 0, row1 = y + g->height > s->clip_y1 ? s->clip_y1 - y : g->height;
    int col0 = x < s->clip_x0 ? s->clip_x0 - x : 0, col1 = x + g->width > s->clip_x1 ? s->clip_x1 - x : g->width;
    if (g->coverage8) {
        for (int row = row0; row < row1; ++row) {
            c2d_blit_mask(b, x + col0, y + row, col1 - col0, g->bitmap + (size_t)row * g->width + col0);
        }
        return;
    }
    uint32_t source[CANVAS2D_FONT_MAX_SIZE];
    for (int row = 0; scaled && row < g->source_height; ++row) {
        source[row] = row_bits(g->bitmap + (size_t)row * stride, stride);
    }
    uint8_t *mask = b->canvas->mask;
    for (int row = row0; row < row1; ++row) {
        const uint8_t *bits = g->bitmap + (size_t)row * stride;
        bool any = false;
        for (int col = col0; col < col1; ++col) {
            uint8_t q = scaled ? scaled_coverage(source, scale, col, row) : bit_at(bits, col) ? 255 : 0;
            mask[col - col0] = q;
            any = any || q;
        }
        if (any) {
            c2d_blit_mask(b, x + col0, y + row, col1 - col0, mask);
        }
    }
}

typedef struct {
    int width, height;
    int left, top, right, bottom;
    bool has_ink;
} text_bounds_t;

static void add_ink(text_bounds_t *bounds, int64_t left, int64_t top, int width, int height)
{
    if (!width || !height) {
        return;
    }
    int l = (int)left, t = (int)top, r = (int)(left + width), btm = (int)(top + height);
    if (!bounds->has_ink) {
        *bounds = (text_bounds_t) {
            .left = l, .top = t, .right = r, .bottom = btm, .has_ink = true
        };
        return;
    }
    bounds->left = l < bounds->left ? l : bounds->left;
    bounds->top = t < bounds->top ? t : bounds->top;
    bounds->right = r > bounds->right ? r : bounds->right;
    bounds->bottom = btm > bounds->bottom ? btm : bounds->bottom;
}

/* Lay out text once for validation and bounds (b == NULL), then again to draw. */
static esp_err_t walk_text(const c2d_blitter_t *b, const glyph_scale_t *scale, int x, int y, const char *text,
                           size_t length, const font_view_t *font, text_bounds_t *bounds)
{
    /* The pen advances in 1/64 pixels; each glyph snaps to the nearest whole pixel. */
    int64_t column = 0, row = 0, widest = 0;
    int previous = -1;
    for (size_t offset = 0; offset < length;) {
        uint32_t cp;
        if (!next_codepoint(text, length, &offset, &cp)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (cp == '\n' || cp == '\r') {
            widest = column > widest ? column : widest;
            column = 0;
            previous = -1;
            if (cp == '\n') {
                row += font->height;
            }
        } else if (cp == '\t') {
            column += font->tab_advance64;
            previous = -1;
        } else {
            glyph_view_t glyph;
            esp_err_t err = glyph_view(font, cp, &glyph);
            if (err != ESP_OK) {
                return err;
            }
            if (font->custom && font->custom->ttf && previous >= 0) {
                column += c2d_ttf_kerning64(font->custom->ttf, previous, glyph.glyph, font->size);
            }
            previous = glyph.glyph;
            int64_t gx = (column + FIXED_ONE / 2) / FIXED_ONE + glyph.x_offset, gy = row + glyph.top_offset;
            if (bounds) {
                add_ink(bounds, gx, gy, glyph.width, glyph.height);
            }
            if (b) {
                draw_glyph(b, scale, (int)(x + gx), (int)(y + gy), &glyph);
            }
            column += glyph.advance64;
        }
        if (column / FIXED_ONE > INT_MAX / 2 || column / FIXED_ONE < -(INT_MAX / 2) || row + font->height > INT_MAX / 2) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    widest = column > widest ? column : widest;
    if (bounds) {
        bounds->width = (int)((widest + FIXED_ONE - 1) / FIXED_ONE);
        bounds->height = length ? (int)(row + font->height) : 0;
    }
    return ESP_OK;
}

esp_err_t canvas2d_text_measure(const char *text, size_t length, const canvas2d_text_options_t *options, int *width,
                                int *height)
{
    if (!text || !options || !width || !height) {
        return ESP_ERR_INVALID_ARG;
    }
    font_view_t font;
    text_bounds_t bounds = {0};
    esp_err_t err = font_view(options, &font);
    if (err == ESP_OK) {
        err = walk_text(NULL, NULL, 0, 0, text, length, &font, &bounds);
    }
    if (err == ESP_OK) {
        *width = bounds.width;
        *height = bounds.height;
    }
    return err;
}

esp_err_t canvas2d_text_metrics(const canvas2d_text_options_t *options, int *ascent, int *line_height)
{
    if (!options || !ascent || !line_height) {
        return ESP_ERR_INVALID_ARG;
    }
    font_view_t font;
    esp_err_t err = font_view(options, &font);
    if (err == ESP_OK) {
        *ascent = font.ascent;
        *line_height = font.height;
    }
    return err;
}

esp_err_t canvas2d_text_fit(const char *text, size_t length, const canvas2d_text_options_t *options, int max_width,
                            size_t *fit_length, int *fit_width)
{
    if (!text || !options || !fit_length || !fit_width) {
        return ESP_ERR_INVALID_ARG;
    }
    *fit_length = 0;
    *fit_width = 0;
    font_view_t font;
    esp_err_t err = font_view(options, &font);
    if (err != ESP_OK) {
        return err;
    }
    int64_t column = 0, widest = 0, limit = (int64_t)(max_width > 0 ? max_width : 0) * FIXED_ONE;
    int previous = -1;
    for (size_t offset = 0; offset < length;) {
        uint32_t cp;
        if (!next_codepoint(text, length, &offset, &cp)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (cp == '\n') {
            break;
        }
        int64_t next = column;
        if (cp == '\r') {
            widest = column > widest ? column : widest;
            next = 0;
            previous = -1;
        } else if (cp == '\t') {
            next += font.tab_advance64;
            previous = -1;
        } else {
            glyph_view_t glyph;
            err = glyph_view(&font, cp, &glyph);
            if (err != ESP_OK) {
                return err;
            }
            if (font.custom && font.custom->ttf && previous >= 0) {
                next += c2d_ttf_kerning64(font.custom->ttf, previous, glyph.glyph, font.size);
            }
            previous = glyph.glyph;
            next += glyph.advance64;
        }
        int64_t extent = next > widest ? next : widest;
        if ((extent + FIXED_ONE - 1) / FIXED_ONE * FIXED_ONE > limit) {
            break;
        }
        column = next;
        *fit_length = offset;
        *fit_width = (int)((extent + FIXED_ONE - 1) / FIXED_ONE);
    }
    return ESP_OK;
}

/*
 * Vector text under a rotating or non-uniform transform: glyph contours laid out in user units at font_size,
 * on unrounded pen positions, each glyph filled through the transform like a bitmap glyph is blended.
 * Without a blitter the text is only validated.
 */
static esp_err_t walk_outline_text(canvas2d_handle_t handle, const c2d_blitter_t *b, float x, float y, const char *text,
                                   size_t length, const font_view_t *font)
{
    c2d_ttf_t *ttf = font->custom->ttf;
    int64_t column = 0, row = 0;
    int previous = -1;
    for (size_t offset = 0; offset < length;) {
        uint32_t cp;
        if (!next_codepoint(text, length, &offset, &cp)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (cp == '\n' || cp == '\r') {
            column = 0;
            previous = -1;
            row += cp == '\n' ? font->height : 0;
        } else if (cp == '\t') {
            column += font->tab_advance64;
            previous = -1;
        } else {
            int glyph;
            int32_t advance64;
            c2d_ttf_advance(ttf, cp, font->size, &glyph, &advance64);
            if (previous >= 0) {
                column += c2d_ttf_kerning64(ttf, previous, glyph, font->size);
            }
            previous = glyph;
            if (b) {
                c2d_outline_t outline;
                c2d_outline_begin(&outline, handle);
                float pen = x + (float)column / FIXED_ONE, baseline = y + (float)(row + font->ascent);
                esp_err_t err = c2d_ttf_outline(ttf, glyph, font->size, pen, baseline, &outline);
                err = err == ESP_OK ? c2d_outline_fill(&outline, b) : err;
                if (err != ESP_OK) {
                    return err;
                }
            }
            column += advance64;
        }
        if (column / FIXED_ONE > INT_MAX / 2 || column / FIXED_ONE < -(INT_MAX / 2) || row + font->height > INT_MAX / 2) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    return ESP_OK;
}

static esp_err_t draw_outline_text(canvas2d_handle_t handle, float x, float y, const char *text, size_t length,
                                   const canvas2d_text_options_t *options)
{
    font_view_t font;
    esp_err_t err = font_view(options, &font);
    if (err == ESP_OK) {
        err = walk_outline_text(handle, NULL, x, y, text, length, &font);
    }
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = options->color;
    c2d_blitter_t b;
    if (err != ESP_OK || !c2d_blitter_init(&b, handle, &paint)) {
        return err;
    }
    return walk_outline_text(handle, &b, x, y, text, length, &font);
}

esp_err_t canvas2d_text_draw(canvas2d_handle_t handle, float x, float y, const char *text, size_t length,
                             const canvas2d_text_options_t *options)
{
    if (!handle || !text || !options || !isfinite(x) || !isfinite(y)) {
        return ESP_ERR_INVALID_ARG;
    }
    const c2d_state_t *s = &handle->state;
    if (!c2d_uniform(s)) {
        return options->font && options->font->ttf ? draw_outline_text(handle, x, y, text, length, options)
               : ESP_ERR_NOT_SUPPORTED;
    }
    canvas2d_text_options_t device_options = *options;
    if (s->m.a != 1.0f) {
        if (options->font && !options->font->ttf) {
            return ESP_ERR_NOT_SUPPORTED;
        }
        float size = roundf((float)options->font_size * s->m.a);
        device_options.font_size = (int)c2d_minf(size, CANVAS2D_FONT_VECTOR_MAX_SIZE + 1);
    }
    font_view_t font;
    text_bounds_t bounds = {0};
    esp_err_t err = font_view(&device_options, &font);
    if (err == ESP_OK) {
        err = walk_text(NULL, NULL, 0, 0, text, length, &font, &bounds);
    }
    float dx = c2d_map_x(s, x, y), dy = c2d_map_y(s, x, y);
    canvas2d_paint_t paint = CANVAS2D_PAINT_DEFAULT();
    paint.color = options->color;
    c2d_blitter_t b;
    if (err != ESP_OK || !bounds.has_ink || !c2d_in_range(dx) || !c2d_in_range(dy) || !c2d_blitter_init(&b, handle, &paint)) {
        return err;
    }
    glyph_scale_t scale;
    if (font.builtin) {
        int sw = font.builtin->width, sh = font.builtin->height;
        build_taps(scale.cols, sw, font.width);
        build_taps(scale.rows, sh, font.height);
        scale.sw = sw;
        scale.dw = font.width;
        scale.dh = font.height;
        scale.area = (uint32_t)sw * (uint32_t)sh;
    }
    int ox = c2d_floor(dx + 0.5f), oy = c2d_floor(dy + 0.5f);
    err = walk_text(&b, &scale, ox, oy, text, length, &font, NULL);
    if (err == ESP_OK) {
        c2d_mark(handle, (float)ox + bounds.left, (float)oy + bounds.top, (float)ox + bounds.right, (float)oy + bounds.bottom);
    }
    return err;
}
