/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_paint.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "lauxlib.h"

#define DISPLAY_GRADIENT_MT "display.CanvasGradient"
#define FIELD_SUGGEST_MAX_DISTANCE 2
#define FIELD_NAME_MAX 32
#define COLOR_TEXT_MAX 64
#define COLOR_CHANNEL_MAX 255.0f
#define COLOR_PERCENT 100.0f
#define COLOR_COMPONENTS_MAX 4
#define ALPHA_CENTI 100U
#define ALPHA_DECIMALS 1000U
#define ALPHA_DIGITS 3

/* Names used by other drawing APIs or earlier versions of this module, with the equivalent name here. */
static const char *const s_alias_names[][2] = {
    {"color", "fillStyle"}, {"fill", "fillStyle"}, {"stroke", "strokeStyle"}, {"width", "lineWidth"},
    {"cap", "lineCap"}, {"join", "lineJoin"}, {"alpha", "globalAlpha"}, {"opacity", "globalAlpha"},
    {"align", "textAlign"}, {"baseline", "textBaseline"}, {"valign", "textBaseline"}, {"size", "font"},
    {"font_size", "font"}, {"fontSize", "font"}, {"color", "clear"}, {"text", "fillText"},
    {"image", "drawImage"}, {"sprite", "drawImage"}, {"clear", "clearRect"}, {"shadow", "fillShadow"},
    {"fill_path", "fill"}, {"stroke_path", "stroke"}, {"begin", "beginFrame"}, {"present", "endFrame"},
    {"quad_to", "quadraticCurveTo"}, {"cubic_to", "bezierCurveTo"}, {"close", "closePath"},
    {"reset", "beginPath"},
};

static const struct {
    const char *name;
    uint32_t rgb;
} s_named_colors[] = {
    {"black", 0x000000}, {"silver", 0xc0c0c0}, {"gray", 0x808080}, {"white", 0xffffff}, {"maroon", 0x800000},
    {"red", 0xff0000}, {"purple", 0x800080}, {"fuchsia", 0xff00ff}, {"green", 0x008000}, {"lime", 0x00ff00},
    {"olive", 0x808000}, {"yellow", 0xffff00}, {"navy", 0x000080}, {"blue", 0x0000ff}, {"teal", 0x008080},
    {"aqua", 0x00ffff}, {"orange", 0xffa500},
};

int lua_display_error(lua_State *L, const char *operation, esp_err_t err)
{
    return luaL_error(L, "display %s failed: %s", operation, esp_err_to_name(err));
}

int lua_display_check_int(lua_State *L, int index, const char *name)
{
    if (!lua_isinteger(L, index)) {
        luaL_error(L, "display %s must be an integer", name);
    }
    lua_Integer value = lua_tointeger(L, index);
    if (value < INT_MIN || value > INT_MAX) {
        luaL_error(L, "display %s is out of range", name);
    }
    return (int)value;
}

float lua_display_check_float(lua_State *L, int index, const char *name)
{
    if (lua_type(L, index) != LUA_TNUMBER) {
        luaL_error(L, "display %s must be a number", name);
    }
    float value = (float)lua_tonumber(L, index);
    if (!isfinite(value)) {
        luaL_error(L, "display %s must be finite", name);
    }
    return value;
}

void lua_display_raw_field(lua_State *L, int table, const char *field)
{
    table = lua_absindex(L, table);
    lua_pushstring(L, field);
    lua_rawget(L, table);
}

int lua_display_field_int(lua_State *L, int table, const char *field, int fallback)
{
    lua_display_raw_field(L, table, field);
    int value = lua_isnil(L, -1) ? fallback : lua_display_check_int(L, -1, field);
    lua_pop(L, 1);
    return value;
}

float lua_display_field_float(lua_State *L, int table, const char *field, float fallback)
{
    lua_display_raw_field(L, table, field);
    float value = lua_isnil(L, -1) ? fallback : lua_display_check_float(L, -1, field);
    lua_pop(L, 1);
    return value;
}

bool lua_display_field_bool(lua_State *L, int table, const char *field, bool fallback)
{
    lua_display_raw_field(L, table, field);
    if (!lua_isnil(L, -1) && !lua_isboolean(L, -1)) {
        luaL_error(L, "display %s must be a boolean", field);
    }
    bool value = lua_isnil(L, -1) ? fallback : lua_toboolean(L, -1);
    lua_pop(L, 1);
    return value;
}

int lua_display_check_option(lua_State *L, int index, const char *name, const char *const names[])
{
    if (lua_type(L, index) != LUA_TSTRING) {
        luaL_error(L, "display %s must be a string", name);
    }
    const char *value = lua_tostring(L, index);
    for (int i = 0; names[i]; ++i) {
        if (strcmp(names[i], value) == 0) {
            return i;
        }
    }
    return luaL_error(L, "display %s '%s' is invalid", name, value);
}

int lua_display_field_option(lua_State *L, int table, const char *field, const char *const names[], int fallback)
{
    lua_display_raw_field(L, table, field);
    int value = fallback;
    if (!lua_isnil(L, -1) || fallback < 0) {
        value = lua_display_check_option(L, -1, field, names);
    }
    lua_pop(L, 1);
    return value;
}

static bool name_allowed(const char *name, const char *const allowed[])
{
    for (size_t i = 0; allowed[i]; ++i) {
        if (strcmp(allowed[i], name) == 0) {
            return true;
        }
    }
    return false;
}

/* Levenshtein distance; names longer than FIELD_NAME_MAX count as too far to suggest. */
static size_t edit_distance(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    if (la > FIELD_NAME_MAX || lb > FIELD_NAME_MAX) {
        return SIZE_MAX;
    }
    size_t row[FIELD_NAME_MAX + 1];
    for (size_t j = 0; j <= lb; ++j) {
        row[j] = j;
    }
    for (size_t i = 1; i <= la; ++i) {
        size_t diagonal = row[0];
        row[0] = i;
        for (size_t j = 1; j <= lb; ++j) {
            size_t above = row[j];
            size_t best = diagonal + (a[i - 1] != b[j - 1]);
            best = above + 1 < best ? above + 1 : best;
            best = row[j - 1] + 1 < best ? row[j - 1] + 1 : best;
            row[j] = best;
            diagonal = above;
        }
    }
    return row[lb];
}

/* snake_case names map to the camelCase name with the same words. */
static const char *camel_match(const char *name, const char *const allowed[])
{
    char camel[FIELD_NAME_MAX + 1];
    size_t n = 0;
    bool upper = false, changed = false;
    for (const char *p = name; *p; ++p) {
        if (*p == '_') {
            upper = n > 0;
            changed = true;
            continue;
        }
        if (n == FIELD_NAME_MAX) {
            return NULL;
        }
        camel[n++] = upper && *p >= 'a' && *p <= 'z' ? (char)(*p - 'a' + 'A') : *p;
        upper = false;
    }
    camel[n] = '\0';
    for (size_t i = 0; changed && allowed[i]; ++i) {
        if (strcmp(allowed[i], camel) == 0) {
            return allowed[i];
        }
    }
    return NULL;
}

static const char *suggest_name(const char *name, const char *const allowed[], bool *alias)
{
    *alias = true;
    for (size_t i = 0; i < sizeof(s_alias_names) / sizeof(s_alias_names[0]); ++i) {
        if (strcmp(s_alias_names[i][0], name) == 0 && name_allowed(s_alias_names[i][1], allowed)) {
            return s_alias_names[i][1];
        }
    }
    const char *camel = camel_match(name, allowed);
    if (camel) {
        return camel;
    }
    *alias = false;
    const char *closest = NULL;
    size_t best = FIELD_SUGGEST_MAX_DISTANCE + 1;
    size_t length = strlen(name);
    for (size_t i = 0; allowed[i]; ++i) {
        size_t distance = edit_distance(name, allowed[i]);
        /* A short name is only a typo of a key it mostly shares. */
        if (distance < best && distance * 2 <= length) {
            best = distance;
            closest = allowed[i];
        }
    }
    return closest;
}

int lua_display_unknown_name(lua_State *L, const char *context, const char *kind, const char *name,
                             const char *const allowed[], bool list)
{
    bool alias;
    const char *suggestion = suggest_name(name, allowed, &alias);
    luaL_Buffer message;
    luaL_where(L, 1);
    luaL_buffinit(L, &message);
    luaL_addstring(&message, "display ");
    luaL_addstring(&message, context);
    luaL_addstring(&message, ": unknown ");
    luaL_addstring(&message, kind);
    luaL_addstring(&message, " '");
    luaL_addstring(&message, name);
    luaL_addchar(&message, '\'');
    if (suggestion) {
        luaL_addstring(&message, alias ? " (use '" : " (did you mean '");
        luaL_addstring(&message, suggestion);
        luaL_addstring(&message, alias ? "')" : "'?)");
    }
    if (list) {
        luaL_addstring(&message, "; valid names are ");
        for (size_t i = 0; allowed[i]; ++i) {
            luaL_addstring(&message, i ? ", " : "");
            luaL_addstring(&message, allowed[i]);
        }
    }
    luaL_pushresult(&message);
    lua_concat(L, 2);
    return lua_error(L);
}

void lua_display_check_fields(lua_State *L, int table, const char *context, const char *const allowed[])
{
    table = lua_absindex(L, table);
    lua_pushnil(L);
    while (lua_next(L, table)) {
        lua_pop(L, 1);
        if (lua_type(L, -1) != LUA_TSTRING) {
            luaL_error(L, "display %s options must be named fields", context);
        }
        const char *name = lua_tostring(L, -1);
        if (!name_allowed(name, allowed)) {
            lua_display_unknown_name(L, context, "option", name, allowed, true);
        }
    }
}

static int hex_digit(char digit)
{
    if (digit >= '0' && digit <= '9') {
        return digit - '0';
    }
    if (digit >= 'a' && digit <= 'f') {
        return digit - 'a' + 10;
    }
    return -1;
}

/* #rgb, #rgba, #rrggbb or #rrggbbaa, already lowercased. */
static bool parse_hex(const char *s, size_t length, canvas2d_color_t *color)
{
    size_t digits = length - 1, per = digits <= 4 ? 1 : 2;
    if (digits != 3 && digits != 4 && digits != 6 && digits != 8) {
        return false;
    }
    uint8_t channels[COLOR_COMPONENTS_MAX] = {0, 0, 0, 255};
    for (size_t i = 0; i < digits / per; ++i) {
        int hi = hex_digit(s[1 + i * per]), lo = per == 2 ? hex_digit(s[2 + i * per]) : hi;
        if (hi < 0 || lo < 0) {
            return false;
        }
        channels[i] = (uint8_t)((hi << 4) | lo);
    }
    *color = (canvas2d_color_t) {
        channels[0], channels[1], channels[2], channels[3]
    };
    return true;
}

static const char *skip_spaces(const char *p)
{
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    return p;
}

/* A number with an optional percent sign; percentages scale to full. */
static bool parse_component(const char **p, float full, float *out)
{
    char *end;
    float value = strtof(*p, &end);
    if (end == *p || !isfinite(value)) {
        return false;
    }
    if (*end == '%') {
        value = value * full / COLOR_PERCENT;
        ++end;
    }
    *p = end;
    *out = value;
    return true;
}

static uint8_t clamp_channel(float value, float full)
{
    value = value < 0 ? 0 : value > full ? full : value;
    return (uint8_t)lroundf(value * COLOR_CHANNEL_MAX / full);
}

/* rgb(r, g, b), rgba(r, g, b, a), or the space-separated rgb(r g b / a) form; p follows the parenthesis. */
static bool parse_rgb(const char *p, canvas2d_color_t *color)
{
    float values[COLOR_COMPONENTS_MAX] = {0, 0, 0, 1};
    int count = 0;
    p = skip_spaces(p);
    while (*p != ')') {
        if (count == COLOR_COMPONENTS_MAX ||
                !parse_component(&p, count < 3 ? COLOR_CHANNEL_MAX : 1.0f, &values[count])) {
            return false;
        }
        ++count;
        p = skip_spaces(p);
        if (*p == ',' || *p == '/') {
            p = skip_spaces(p + 1);
        }
    }
    if (count < 3 || *skip_spaces(p + 1) != '\0') {
        return false;
    }
    *color = (canvas2d_color_t) {
        clamp_channel(values[0], COLOR_CHANNEL_MAX), clamp_channel(values[1], COLOR_CHANNEL_MAX),
                      clamp_channel(values[2], COLOR_CHANNEL_MAX), clamp_channel(values[3], 1.0f),
    };
    return true;
}

static bool parse_css_color(const char *value, size_t length, canvas2d_color_t *color)
{
    char lower[COLOR_TEXT_MAX];
    while (length > 0 && (value[length - 1] == ' ' || value[length - 1] == '\t')) {
        --length;
    }
    while (length > 0 && (*value == ' ' || *value == '\t')) {
        ++value;
        --length;
    }
    if (length == 0 || length >= sizeof(lower)) {
        return false;
    }
    for (size_t i = 0; i < length; ++i) {
        char c = value[i];
        lower[i] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
    }
    lower[length] = '\0';
    if (lower[0] == '#') {
        return parse_hex(lower, length, color);
    }
    if (strncmp(lower, "rgba(", 5) == 0) {
        return parse_rgb(lower + 5, color);
    }
    if (strncmp(lower, "rgb(", 4) == 0) {
        return parse_rgb(lower + 4, color);
    }
    if (strcmp(lower, "transparent") == 0) {
        *color = (canvas2d_color_t) {
            0
        };
        return true;
    }
    for (size_t i = 0; i < sizeof(s_named_colors) / sizeof(s_named_colors[0]); ++i) {
        if (strcmp(lower, s_named_colors[i].name) == 0) {
            uint32_t rgb = s_named_colors[i].rgb;
            *color = (canvas2d_color_t) {
                (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, 255
            };
            return true;
        }
    }
    return false;
}

canvas2d_color_t lua_display_check_color(lua_State *L, int index, const char *name)
{
    canvas2d_color_t color = {0};
    if (lua_isinteger(L, index)) {
        int64_t value = lua_tointeger(L, index);
        if (value < INT32_MIN || value > UINT32_MAX) {
            luaL_error(L, "display %s packed color is out of range", name);
        }
        uint32_t packed = (uint32_t)value;
        color = (canvas2d_color_t) {
            (uint8_t)(packed >> 16), (uint8_t)(packed >> 8), (uint8_t)packed, (uint8_t)(packed >> 24)
        };
    } else if (lua_type(L, index) == LUA_TSTRING) {
        size_t length;
        const char *value = lua_tolstring(L, index, &length);
        if (!parse_css_color(value, length, &color)) {
            luaL_error(L, "display %s '%s' is not a supported CSS color", name, value);
        }
    } else {
        luaL_error(L, "display %s must be a CSS color string or a packed 0xAARRGGBB integer", name);
    }
    return color;
}

void lua_display_push_color(lua_State *L, canvas2d_color_t color)
{
    char text[COLOR_TEXT_MAX];
    if (color.a == 255) {
        snprintf(text, sizeof(text), "#%02x%02x%02x", color.r, color.g, color.b);
    } else {
        /* CSS alpha: two decimals when they round-trip to the same byte, else three; no float printf. */
        unsigned centi = (color.a * ALPHA_CENTI + 127U) / 255U, milli, digits;
        if ((centi * 255U + ALPHA_CENTI / 2U) / ALPHA_CENTI == color.a) {
            milli = centi;
            digits = ALPHA_DIGITS - 1;
        } else {
            milli = (color.a * ALPHA_DECIMALS + 127U) / 255U;
            digits = ALPHA_DIGITS;
        }
        while (digits > 0 && milli % 10U == 0) {
            milli /= 10U;
            --digits;
        }
        char fraction[ALPHA_DIGITS + 2] = "0";
        if (digits > 0) {
            fraction[0] = '.';
            for (unsigned i = digits; i > 0; --i, milli /= 10U) {
                fraction[i] = (char)('0' + milli % 10U);
            }
            fraction[digits + 1] = '\0';
        }
        snprintf(text, sizeof(text), "rgba(%u, %u, %u, %s%s)", color.r, color.g, color.b, digits ? "0" : "",
                 fraction);
    }
    lua_pushstring(L, text);
}

lua_display_gradient_t *lua_display_test_gradient(lua_State *L, int index)
{
    return luaL_testudata(L, index, DISPLAY_GRADIENT_MT);
}

static lua_display_gradient_t *new_gradient(lua_State *L)
{
    lua_display_gradient_t *gradient = lua_newuserdatauv(L, sizeof(*gradient), 0);
    memset(gradient, 0, sizeof(*gradient));
    luaL_setmetatable(L, DISPLAY_GRADIENT_MT);
    return gradient;
}

void lua_display_push_linear_gradient(lua_State *L, float x0, float y0, float x1, float y1)
{
    lua_display_gradient_t *gradient = new_gradient(L);
    gradient->x0 = x0;
    gradient->y0 = y0;
    gradient->x1 = x1;
    gradient->y1 = y1;
}

void lua_display_push_radial_gradient(lua_State *L, float cx, float cy, float radius)
{
    lua_display_gradient_t *gradient = new_gradient(L);
    gradient->radial = true;
    gradient->x0 = cx;
    gradient->y0 = cy;
    gradient->radius = radius;
}

const canvas2d_gradient_t *lua_display_gradient_resolve(lua_display_gradient_t *g)
{
    if (!g->built) {
        esp_err_t err = ESP_ERR_INVALID_ARG;
        if (g->count > 0) {
            err = g->radial ? canvas2d_gradient_init_radial(&g->gradient, g->x0, g->y0, g->radius, g->stops, g->count)
                  : canvas2d_gradient_init_linear(&g->gradient, g->x0, g->y0, g->x1, g->y1, g->stops, g->count);
        }
        /* Degenerate geometry paints nothing, as in HTML Canvas. */
        g->drawable = err == ESP_OK;
        g->built = true;
    }
    return g->drawable ? &g->gradient : NULL;
}

static int gradient_add_color_stop(lua_State *L)
{
    lua_display_gradient_t *g = luaL_checkudata(L, 1, DISPLAY_GRADIENT_MT);
    float offset = lua_display_check_float(L, 2, "color stop offset");
    canvas2d_color_t color = lua_display_check_color(L, 3, "color stop");
    if (offset < 0 || offset > 1) {
        return luaL_error(L, "display color stop offset must be in [0, 1]");
    }
    if (g->count == CANVAS2D_GRADIENT_MAX_STOPS) {
        return luaL_error(L, "display gradient holds at most %d color stops", CANVAS2D_GRADIENT_MAX_STOPS);
    }
    size_t at = g->count;
    while (at > 0 && g->stops[at - 1].offset > offset) {
        g->stops[at] = g->stops[at - 1];
        --at;
    }
    g->stops[at] = (canvas2d_stop_t) {
        .offset = offset, .color = color
    };
    g->count++;
    g->built = false;
    g->version++;
    return 0;
}

void lua_display_paint_open(lua_State *L)
{
    if (luaL_newmetatable(L, DISPLAY_GRADIENT_MT)) {
        lua_newtable(L);
        lua_pushcfunction(L, gradient_add_color_stop);
        lua_setfield(L, -2, "addColorStop");
        lua_setfield(L, -2, "__index");
    }
    lua_pop(L, 1);
}
