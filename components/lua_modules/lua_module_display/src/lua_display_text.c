/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_text.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "canvas2d_text.h"
#include "claw_lua_module.h"
#include "claw_utils_font.h"
#include "lua_display_paint.h"

#define DISPLAY_FONT_MT "display.FontFace"
#define FONT_FAMILY_MAX 32
#define FONT_VALUE_MAX 64
#define FONT_BUILTIN_FAMILY "sans-serif"
#define TEXT_ELLIPSIS "..."
#define TEXT_BOX_SIZE_MAX INT16_MAX

struct lua_display_font_t {
    canvas2d_font_handle_t handle;  /*!< Loaded font, or NULL once closed */
    claw_utils_font_t asset;        /*!< Shared cache ref or private backing bytes */
    char family[FONT_FAMILY_MAX];   /*!< Family name as registered */
};

typedef enum {
    BOX_ALIGN_LEFT = 0,
    BOX_ALIGN_CENTER,
    BOX_ALIGN_RIGHT,
} box_align_t;

typedef enum {
    BOX_VALIGN_TOP = 0,
    BOX_VALIGN_MIDDLE,
    BOX_VALIGN_BOTTOM,
} box_valign_t;

/* fillTextBox layout options. */
typedef struct {
    box_align_t align;
    box_valign_t valign;
    int max_width, max_lines, line_height;
    bool wrap, ellipsis;
} box_style_t;

typedef struct {
    canvas2d_handle_t canvas; /* NULL while measuring */
    const box_style_t *style;
    canvas2d_text_options_t options;
    int line_height, lines, widest;
    float x, y;
} text_layout_t;

/* The registry maps lowercase family names to font faces. */
static const char s_font_registry_key = 0;

static const char *const s_ignored_font_words[] = {"normal", "italic", "oblique", "bold", "bolder", "lighter", NULL};
static const char *const s_generic_families[] = {
    "sans-serif", "serif", "monospace", "system-ui", "cursive", "fantasy", "ui-sans-serif", "ui-monospace", NULL,
};

static void lowercase(char *dst, const char *src, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        char c = src[i];
        dst[i] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    dst[length] = '\0';
}

static bool word_in(const char *word, size_t length, const char *const words[])
{
    for (size_t i = 0; words[i]; ++i) {
        if (strlen(words[i]) == length && strncmp(words[i], word, length) == 0) {
            return true;
        }
    }
    return false;
}

static bool is_weight(const char *word, size_t length)
{
    for (size_t i = 0; i < length; ++i) {
        if (word[i] < '0' || word[i] > '9') {
            return false;
        }
    }
    return length > 0;
}

/* Push the registered face for a family, lowercased in place, and return it; pushes nothing on a miss. */
static lua_display_font_t *find_family(lua_State *L, const char *family)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_font_registry_key);
    lua_getfield(L, -1, family);
    lua_remove(L, -2);
    lua_display_font_t *font = luaL_testudata(L, -1, DISPLAY_FONT_MT);
    if (!font) {
        lua_pop(L, 1);
    }
    return font;
}

lua_display_font_t *lua_display_font_parse(lua_State *L, int index, int *size)
{
    size_t length;
    if (lua_type(L, index) != LUA_TSTRING) {
        luaL_error(L, "display font must be a string such as \"16px sans-serif\"");
    }
    const char *value = lua_tolstring(L, index, &length);
    char text[FONT_VALUE_MAX];
    if (length >= sizeof(text)) {
        luaL_error(L, "display font is longer than %d bytes", FONT_VALUE_MAX - 1);
    }
    lowercase(text, value, length);
    const char *p = text;
    while (true) {
        while (*p == ' ') {
            ++p;
        }
        size_t word = strcspn(p, " ");
        if (!word_in(p, word, s_ignored_font_words) && !is_weight(p, word)) {
            break;
        }
        p += word;
    }
    char *end;
    float pixels = strtof(p, &end);
    if (end == p || strncmp(end, "px", 2) != 0 || !(pixels >= 1) || pixels > INT16_MAX) {
        luaL_error(L, "display font '%s' needs a size such as \"16px sans-serif\"", value);
    }
    *size = (int)lroundf(pixels);
    p = end + 2;
    bool any = false;
    while (*p) {
        size_t span = strcspn(p, ",");
        char family[FONT_FAMILY_MAX];
        const char *start = p, *stop = p + span;
        while (start < stop && (*start == ' ' || *start == '"' || *start == '\'')) {
            ++start;
        }
        while (stop > start && (stop[-1] == ' ' || stop[-1] == '"' || stop[-1] == '\'')) {
            --stop;
        }
        p += span + (p[span] == ',');
        if (stop == start) {
            continue;
        }
        any = true;
        size_t n = (size_t)(stop - start);
        if (n >= sizeof(family)) {
            continue;
        }
        memcpy(family, start, n);
        family[n] = '\0';
        lua_display_font_t *font = find_family(L, family);
        if (font) {
            return font;
        }
        if (word_in(family, n, s_generic_families)) {
            break;
        }
    }
    if (!any) {
        luaL_error(L, "display font '%s' names no family", value);
    }
    lua_pushnil(L);
    return NULL;
}

void lua_display_font_push_name(lua_State *L, const lua_display_font_t *font, int size)
{
    char text[FONT_VALUE_MAX];
    snprintf(text, sizeof(text), "%dpx %s", size, font ? font->family : FONT_BUILTIN_FAMILY);
    lua_pushstring(L, text);
}

/* Sizes outside the font's range are clamped; bitmap DFN1 fonts ignore the size. */
static canvas2d_text_options_t text_options(lua_State *L, const lua_display_context_state_t *s)
{
    canvas2d_text_options_t options = {0};
    if (s->font) {
        if (!s->font->handle) {
            luaL_error(L, "display font '%s' is closed", s->font->family);
        }
        options.font = s->font->handle;
    }
    int maximum = options.font ? CANVAS2D_FONT_VECTOR_MAX_SIZE : CANVAS2D_FONT_MAX_SIZE;
    int size = s->font_size;
    options.font_size = size < CANVAS2D_FONT_MIN_SIZE ? CANVAS2D_FONT_MIN_SIZE : size > maximum ? maximum : size;
    return options;
}

/* Text is filled with fillStyle, which must be a color, faded by globalAlpha; false when invisible. */
static bool text_color(lua_State *L, const lua_display_context_state_t *s, canvas2d_text_options_t *options)
{
    if (s->fill.gradient) {
        luaL_error(L, "display text needs a color fillStyle, not a gradient");
    }
    options->color = s->fill.color;
    options->color.a = (uint8_t)((options->color.a * s->alpha8 + 127U) / 255U);
    return options->color.a > 0;
}

static size_t utf8_length(unsigned char lead)
{
    return lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 1;
}

/* Prefer breaking after the last space that fits; otherwise break between codepoints. */
static size_t break_length(const char *text, size_t fit, size_t length)
{
    if (fit == 0) {
        size_t first = utf8_length((unsigned char)text[0]);
        return first < length ? first : length;
    }
    if (fit < length && text[fit] == ' ') {
        return fit;
    }
    for (size_t i = fit; i > 1; --i) {
        if (text[i - 1] == ' ') {
            return i;
        }
    }
    return fit;
}

static size_t trim_spaces(const char *text, size_t length)
{
    while (length > 0 && text[length - 1] == ' ') {
        --length;
    }
    return length;
}

/* width covers the whole line; a trailing ellipsis of ellipsis_width is drawn after the text. */
static esp_err_t emit_line(text_layout_t *t, const char *text, size_t length, int width, int ellipsis_width)
{
    if (t->canvas) {
        float x = t->style->align == BOX_ALIGN_CENTER ? t->x - width / 2.0f :
                  t->style->align == BOX_ALIGN_RIGHT ? t->x - (float)width : t->x;
        float y = t->y + (float)t->lines * (float)t->line_height;
        esp_err_t err = length > 0 ? canvas2d_text_draw(t->canvas, x, y, text, length, &t->options) : ESP_OK;
        if (err == ESP_OK && ellipsis_width > 0) {
            err = canvas2d_text_draw(t->canvas, x + (float)(width - ellipsis_width), y, TEXT_ELLIPSIS,
                                     strlen(TEXT_ELLIPSIS), &t->options);
        }
        if (err != ESP_OK) {
            return err;
        }
    }
    t->widest = width > t->widest ? width : t->widest;
    ++t->lines;
    return ESP_OK;
}

static esp_err_t measure_line(const text_layout_t *t, const char *text, size_t length, int *width)
{
    int height = 0;
    *width = 0;
    return length ? canvas2d_text_measure(text, length, &t->options, width, &height) : ESP_OK;
}

/* Lay out the last visible line of a paragraph, ending it with an ellipsis when text was cut. */
static esp_err_t emit_last(text_layout_t *t, const char *text, size_t length, size_t fit, int fit_width, bool more)
{
    const box_style_t *style = t->style;
    if (!more && fit == length) {
        return emit_line(t, text, length, fit_width, 0);
    }
    if (!style->ellipsis) {
        return emit_line(t, text, fit, fit_width, 0);
    }
    int dots = 0;
    esp_err_t err = measure_line(t, TEXT_ELLIPSIS, strlen(TEXT_ELLIPSIS), &dots);
    size_t keep = length;
    int keep_width = 0;
    if (err == ESP_OK && style->max_width > 0) {
        err = canvas2d_text_fit(text, length, &t->options, style->max_width - dots, &keep, &keep_width);
    } else if (err == ESP_OK) {
        err = measure_line(t, text, length, &keep_width);
    }
    if (err != ESP_OK) {
        return err;
    }
    size_t trimmed = trim_spaces(text, keep);
    if (trimmed != keep) {
        err = measure_line(t, text, trimmed, &keep_width);
    }
    return err == ESP_OK ? emit_line(t, text, trimmed, keep_width + dots, dots) : err;
}

static esp_err_t layout_text(text_layout_t *t, const char *text, size_t length)
{
    const box_style_t *style = t->style;
    size_t position = 0;
    while (true) {
        const char *newline = memchr(text + position, '\n', length - position);
        size_t end = newline ? (size_t)(newline - text) : length;
        const char *line = text + position;
        size_t remaining = end - position;
        while (true) {
            bool last = style->max_lines > 0 && t->lines == style->max_lines - 1;
            size_t fit = remaining;
            int fit_width = 0;
            esp_err_t err = style->max_width > 0 ?
                            canvas2d_text_fit(line, remaining, &t->options, style->max_width, &fit, &fit_width) :
                            measure_line(t, line, remaining, &fit_width);
            if (err != ESP_OK) {
                return err;
            }
            if (fit < remaining && style->wrap && !last) {
                size_t cut = break_length(line, fit, remaining);
                size_t shown = trim_spaces(line, cut);
                int width = 0;
                err = measure_line(t, line, shown, &width);
                if (err == ESP_OK) {
                    err = emit_line(t, line, shown, width, 0);
                }
                if (err != ESP_OK) {
                    return err;
                }
                line += cut;
                remaining -= cut;
                while (remaining > 0 && *line == ' ') {
                    ++line;
                    --remaining;
                }
                continue;
            }
            err = emit_last(t, line, remaining, fit, fit_width, last && end < length);
            if (err != ESP_OK || last) {
                return err;
            }
            break;
        }
        if (end >= length) {
            return ESP_OK;
        }
        position = end + 1;
    }
}

static int block_height(const text_layout_t *t)
{
    int64_t height = (int64_t)t->lines * t->line_height;
    return height > INT_MAX ? INT_MAX : (int)height;
}

/* Run the box layout; drawing first measures the block when vertical alignment needs its height. */
static esp_err_t run_box_layout(canvas2d_handle_t canvas, float x, float y, const char *text, size_t length,
                                const box_style_t *style, const canvas2d_text_options_t *options,
                                int *width, int *height)
{
    *width = 0;
    *height = 0;
    if (length == 0) {
        return ESP_OK;
    }
    text_layout_t layout = {
        .style = style, .options = *options, .line_height = style->line_height, .x = x, .y = y
    };
    if (layout.line_height == 0) {
        int ascent;
        esp_err_t err = canvas2d_text_metrics(options, &ascent, &layout.line_height);
        if (err != ESP_OK) {
            return err;
        }
    }
    if (!canvas || style->valign != BOX_VALIGN_TOP) {
        esp_err_t err = layout_text(&layout, text, length);
        if (err != ESP_OK) {
            return err;
        }
        *width = layout.widest;
        *height = block_height(&layout);
        if (!canvas) {
            return ESP_OK;
        }
        layout.y -= style->valign == BOX_VALIGN_MIDDLE ? *height / 2.0f : (float)(*height);
        layout.lines = 0;
        layout.widest = 0;
    }
    layout.canvas = canvas;
    esp_err_t err = layout_text(&layout, text, length);
    *width = layout.widest;
    *height = block_height(&layout);
    return err;
}

static int field_size(lua_State *L, int table, const char *field)
{
    float value = lua_display_field_float(L, table, field, 0);
    if (value < 0 || value > TEXT_BOX_SIZE_MAX) {
        luaL_error(L, "display %s must be between 0 and %d", field, TEXT_BOX_SIZE_MAX);
    }
    return (int)lroundf(value);
}

/* Box options at index, with alignment from textAlign and textBaseline. */
static void check_box_style(lua_State *L, int index, const lua_display_context_state_t *s, box_style_t *style)
{
    static const char *const fields[] = {"maxWidth", "wrap", "maxLines", "ellipsis", "lineHeight", NULL};
    *style = (box_style_t) {
        .align = s->text_align == LUA_DISPLAY_ALIGN_CENTER ? BOX_ALIGN_CENTER :
                 s->text_align == LUA_DISPLAY_ALIGN_END || s->text_align == LUA_DISPLAY_ALIGN_RIGHT ? BOX_ALIGN_RIGHT :
                 BOX_ALIGN_LEFT,
                 .valign = s->text_baseline == LUA_DISPLAY_BASELINE_MIDDLE ? BOX_VALIGN_MIDDLE :
                           s->text_baseline == LUA_DISPLAY_BASELINE_BOTTOM || s->text_baseline == LUA_DISPLAY_BASELINE_IDEOGRAPHIC ?
                           BOX_VALIGN_BOTTOM : BOX_VALIGN_TOP,
    };
    if (lua_isnoneornil(L, index)) {
        return;
    }
    luaL_checktype(L, index, LUA_TTABLE);
    lua_display_check_fields(L, index, "text box", fields);
    style->max_width = field_size(L, index, "maxWidth");
    style->line_height = field_size(L, index, "lineHeight");
    style->max_lines = lua_display_field_int(L, index, "maxLines", 0);
    if (style->max_lines < 0) {
        luaL_error(L, "display maxLines must not be negative");
    }
    style->wrap = lua_display_field_bool(L, index, "wrap", false);
    style->ellipsis = lua_display_field_bool(L, index, "ellipsis", false);
}

static int text_fill(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    size_t length;
    const char *text = luaL_checklstring(L, 2, &length);
    float x = lua_display_check_float(L, 3, "x"), y = lua_display_check_float(L, 4, "y");
    if (!lua_isnoneornil(L, 5)) {
        return luaL_error(L, "display fillText does not support maxWidth; use fillTextBox");
    }
    const lua_display_context_state_t *s = &ctx->state;
    canvas2d_text_options_t options = text_options(L, s);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    if (!text_color(L, s, &options) || length == 0) {
        return 0;
    }
    esp_err_t err = ESP_OK;
    if (s->text_align != LUA_DISPLAY_ALIGN_START && s->text_align != LUA_DISPLAY_ALIGN_LEFT) {
        int width = 0, height = 0;
        err = canvas2d_text_measure(text, length, &options, &width, &height);
        x -= s->text_align == LUA_DISPLAY_ALIGN_CENTER ? width / 2.0f : (float)width;
    }
    if (err == ESP_OK && s->text_baseline != LUA_DISPLAY_BASELINE_TOP &&
            s->text_baseline != LUA_DISPLAY_BASELINE_HANGING) {
        int ascent, line_height;
        err = canvas2d_text_metrics(&options, &ascent, &line_height);
        y -= s->text_baseline == LUA_DISPLAY_BASELINE_ALPHABETIC ? (float)ascent :
             s->text_baseline == LUA_DISPLAY_BASELINE_MIDDLE ? line_height / 2.0f : (float)line_height;
    }
    if (err == ESP_OK) {
        err = canvas2d_text_draw(canvas, x, y, text, length, &options);
    }
    return err == ESP_OK ? 0 : lua_display_error(L, "fillText", err);
}

static void set_number(lua_State *L, const char *field, lua_Number value)
{
    lua_pushnumber(L, value);
    lua_setfield(L, -2, field);
}

static int text_measure(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    size_t length;
    const char *text = luaL_checklstring(L, 2, &length);
    canvas2d_text_options_t options = text_options(L, &ctx->state);
    int width = 0, height = 0, ascent = 0, line_height = 0;
    esp_err_t err = length ? canvas2d_text_measure(text, length, &options, &width, &height) : ESP_OK;
    if (err == ESP_OK) {
        err = canvas2d_text_metrics(&options, &ascent, &line_height);
    }
    if (err != ESP_OK) {
        return lua_display_error(L, "measureText", err);
    }
    lua_createtable(L, 0, 3);
    set_number(L, "width", width);
    set_number(L, "fontBoundingBoxAscent", ascent);
    set_number(L, "fontBoundingBoxDescent", line_height - ascent);
    return 1;
}

static int text_fill_box(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    size_t length;
    const char *text = luaL_checklstring(L, 2, &length);
    float x = lua_display_check_float(L, 3, "x"), y = lua_display_check_float(L, 4, "y");
    const lua_display_context_state_t *s = &ctx->state;
    box_style_t style;
    check_box_style(L, 5, s, &style);
    canvas2d_text_options_t options = text_options(L, s);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    if (!text_color(L, s, &options)) {
        return 0;
    }
    int width, height;
    esp_err_t err = run_box_layout(canvas, x, y, text, length, &style, &options, &width, &height);
    return err == ESP_OK ? 0 : lua_display_error(L, "fillTextBox", err);
}

static int text_measure_box(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    size_t length;
    const char *text = luaL_checklstring(L, 2, &length);
    box_style_t style;
    check_box_style(L, 3, &ctx->state, &style);
    canvas2d_text_options_t options = text_options(L, &ctx->state);
    int width, height;
    esp_err_t err = run_box_layout(NULL, 0, 0, text, length, &style, &options, &width, &height);
    if (err != ESP_OK) {
        return lua_display_error(L, "measureTextBox", err);
    }
    lua_pushinteger(L, width);
    lua_pushinteger(L, height);
    return 2;
}

const luaL_Reg lua_display_text_methods[] = {
    {"fillText", text_fill}, {"measureText", text_measure}, {"fillTextBox", text_fill_box},
    {"measureTextBox", text_measure_box},
    {NULL, NULL},
};

static int font_close(lua_State *L)
{
    lua_display_font_t *font = luaL_checkudata(L, 1, DISPLAY_FONT_MT);
    /* Destroy the canvas2d handle before releasing the backing font bytes it borrows. */
    canvas2d_font_delete(font->handle);
    font->handle = NULL;
    claw_utils_font_release(&font->asset);
    return 0;
}

static int font_load(lua_State *L)
{
    size_t family_length;
    const char *family = luaL_checklstring(L, 1, &family_length);
    const char *path = luaL_checkstring(L, 2);
    if (family_length == 0 || family_length >= FONT_FAMILY_MAX || strpbrk(family, ",\"'")) {
        return luaL_error(L, "display font family must be 1 to %d characters without commas or quotes",
                          FONT_FAMILY_MAX - 1);
    }
    lua_display_font_t *font = lua_newuserdatauv(L, sizeof(*font), 0);
    memset(font, 0, sizeof(*font));
    memcpy(font->family, family, family_length);
    luaL_setmetatable(L, DISPLAY_FONT_MT);
    esp_err_t err = claw_utils_font_acquire(path, &font->asset);
    if (err != ESP_OK) {
        if (err == ESP_ERR_NO_MEM) {
            return claw_lua_module_error(L, "no_memory", "not enough memory for the font");
        }
        if (err == ESP_ERR_INVALID_SIZE) {
            return claw_lua_module_error(L, "invalid_font", "font file is not a supported font");
        }
        return claw_lua_module_error(L, "not_found", "font file could not be opened");
    }
    err = canvas2d_font_create_memory(font->asset.bytes, font->asset.size, &font->handle);
    if (err != ESP_OK) {
        claw_utils_font_release(&font->asset);
    }
    switch (err) {
    case ESP_OK:
        break;
    case ESP_ERR_NOT_FOUND:
        return claw_lua_module_error(L, "not_found", "font file could not be opened");
    case ESP_ERR_INVALID_SIZE:
        return claw_lua_module_error(L, "invalid_font", "font file is not a supported font");
    case ESP_ERR_NO_MEM:
        return claw_lua_module_error(L, "no_memory", "not enough memory for the font");
    default:
        return lua_display_error(L, "loadFont", err);
    }
    char key[FONT_FAMILY_MAX];
    lowercase(key, family, family_length);
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_font_registry_key);
    lua_pushvalue(L, -2);
    lua_setfield(L, -2, key);
    lua_pop(L, 1);
    return 1;
}

void lua_display_text_open(lua_State *L)
{
    if (luaL_newmetatable(L, DISPLAY_FONT_MT)) {
        lua_pushcfunction(L, font_close);
        lua_setfield(L, -2, "__gc");
        lua_pushcfunction(L, font_close);
        lua_setfield(L, -2, "__close");
        lua_newtable(L);
        lua_pushcfunction(L, font_close);
        lua_setfield(L, -2, "close");
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
    if (lua_rawgetp(L, LUA_REGISTRYINDEX, &s_font_registry_key) != LUA_TTABLE) {
        lua_newtable(L);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &s_font_registry_key);
    }
    lua_pop(L, 1);
    lua_pushcfunction(L, font_load);
    lua_setfield(L, -2, "loadFont");
}
