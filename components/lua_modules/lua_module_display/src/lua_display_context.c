/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_context.h"

#include <math.h>
#include <string.h>
#include "canvas2d_path.h"
#include "lauxlib.h"
#include "lua_display_mesh.h"
#include "lua_display_screen.h"
#include "lua_display_surface.h"
#include "lua_display_text.h"

#define CONTEXT_TYPE_2D "2d"
#define OWNER_UV_CONTEXT 1
#define CONTEXT_UV_OWNER 1
#define CONTEXT_UV_LEVELS 2
#define CONTEXT_LEVELS (CANVAS2D_STATE_DEPTH + 1) /* the current state plus every saved one */
#define DEFAULT_FONT_SIZE 10
#define ALPHA_SCALE 255.0f
#define NAME_LIST_MAX 96

/* Per-state references that keep styles and fonts alive: one user value per kind and state level. */
typedef enum {
    SLOT_FILL = 0,
    SLOT_STROKE,
    SLOT_FONT,
    SLOT_COUNT,
} slot_kind_t;

#define CONTEXT_USER_VALUES (CONTEXT_UV_LEVELS - 1 + CONTEXT_LEVELS * SLOT_COUNT)

typedef enum {
    PROP_FILL_STYLE = 0,
    PROP_STROKE_STYLE,
    PROP_LINE_WIDTH,
    PROP_LINE_CAP,
    PROP_LINE_JOIN,
    PROP_GLOBAL_ALPHA,
    PROP_FONT,
    PROP_TEXT_ALIGN,
    PROP_TEXT_BASELINE,
    PROP_SMOOTHING,
    PROP_CANVAS,
    PROP_COUNT,
} prop_t;

static const char *const s_props[PROP_COUNT + 1] = {
    "fillStyle", "strokeStyle", "lineWidth", "lineCap", "lineJoin", "globalAlpha", "font", "textAlign",
    "textBaseline", "imageSmoothingEnabled", "canvas", NULL,
};
static const char *const s_caps[] = {"butt", "round", "square", NULL};
static const char *const s_joins[] = {"miter", "round", "bevel", NULL};
static const char *const s_aligns[] = {"start", "end", "left", "right", "center", NULL};
static const char *const s_baselines[] = {"top", "hanging", "middle", "alphabetic", "ideographic", "bottom", NULL};
static const char *const s_fill_rules[] = {"nonzero", "evenodd", NULL};

static int slot(int level, slot_kind_t kind)
{
    return CONTEXT_UV_LEVELS + level * SLOT_COUNT + (int)kind;
}

static uint8_t mul255(uint8_t a, uint8_t b)
{
    return (uint8_t)((a * b + 127U) / 255U);
}

lua_display_context_t *lua_display_check_context(lua_State *L, int index)
{
    return luaL_checkudata(L, index, LUA_DISPLAY_CONTEXT_MT);
}

canvas2d_handle_t lua_display_active_canvas(const lua_display_context_t *ctx)
{
    if (!ctx->owner_is_screen) {
        lua_display_surface_t *surface = ctx->owner;
        return surface->canvas;
    }
    lua_display_screen_t *screen = ctx->owner;
    return screen->handle ? display_canvas(screen->handle) : NULL;
}

canvas2d_handle_t lua_display_context_canvas(lua_State *L, lua_display_context_t *ctx)
{
    canvas2d_handle_t canvas = lua_display_active_canvas(ctx);
    if (!canvas) {
        if (!ctx->owner_is_screen) {
            luaL_error(L, "display OffscreenCanvas is closed");
        }
        if (!((lua_display_screen_t *)ctx->owner)->handle) {
            luaL_error(L, "display screen is closed");
        }
        luaL_error(L, "display frame is not active; call beginFrame() first");
    }
    return canvas;
}

canvas2d_handle_t lua_display_check_canvas(lua_State *L)
{
    return lua_display_context_canvas(L, lua_display_check_context(L, 1));
}

canvas2d_format_t lua_display_target_format(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    if (!ctx->owner_is_screen) {
        lua_display_surface_t *surface = ctx->owner;
        if (!surface->canvas) {
            luaL_error(L, "display OffscreenCanvas is closed");
        }
        return lua_display_surface_format(surface);
    }
    lua_display_screen_t *screen = ctx->owner;
    if (!screen->handle) {
        luaL_error(L, "display screen is closed");
    }
    bool rgb565 = display_get_config(screen->handle)->pixel_format == DISPLAY_PIXEL_FORMAT_RGB565;
    return rgb565 ? CANVAS2D_FORMAT_RGB565 : CANVAS2D_FORMAT_BGR888;
}

bool lua_display_context_owns(lua_State *L, int index)
{
    index = lua_absindex(L, index);
    lua_getiuservalue(L, 1, CONTEXT_UV_OWNER);
    bool owns = lua_rawequal(L, -1, index);
    lua_pop(L, 1);
    return owns;
}

lua_display_path_t *lua_display_context_path(lua_State *L, int index)
{
    return &lua_display_check_context(L, index)->path;
}

/* Resolve the fill or stroke style and line state into a paint valid for the current call; false draws nothing. */
static bool lua_display_context_paint(lua_display_context_t *ctx, bool stroke, canvas2d_paint_t *paint)
{
    const lua_display_context_state_t *s = &ctx->state;
    const lua_display_style_t *style = stroke ? &s->stroke : &s->fill;
    *paint = (canvas2d_paint_t) {
        .color = style->color, .width = s->line_width, .cap = s->cap, .join = s->join, .antialias = true,
    };
    if (s->alpha8 == 0) {
        return false;
    }
    if (!style->gradient) {
        paint->color.a = mul255(paint->color.a, s->alpha8);
        return true;
    }
    const canvas2d_gradient_t *gradient = lua_display_gradient_resolve(style->gradient);
    if (!gradient) {
        return false;
    }
    if (s->alpha8 != UINT8_MAX) {
        if (ctx->faded_source != style->gradient || ctx->faded_version != style->gradient->version ||
                ctx->faded_alpha != s->alpha8) {
            ctx->faded = *gradient;
            for (size_t i = 0; i < CANVAS2D_GRADIENT_LUT_SIZE; ++i) {
                ctx->faded.lut[i].a = mul255(ctx->faded.lut[i].a, s->alpha8);
            }
            ctx->faded_source = style->gradient;
            ctx->faded_version = style->gradient->version;
            ctx->faded_alpha = s->alpha8;
        }
        gradient = &ctx->faded;
    }
    paint->gradient = gradient;
    return true;
}

static void default_state(lua_display_context_state_t *s)
{
    *s = (lua_display_context_state_t) {
        .fill = {.color = {0, 0, 0, UINT8_MAX}}, .stroke = {.color = {0, 0, 0, UINT8_MAX}},
        .line_width = 1.0f, .alpha = 1.0f, .alpha8 = UINT8_MAX, .cap = CANVAS2D_CAP_BUTT, .join = CANVAS2D_JOIN_MITER,
        .font_size = DEFAULT_FONT_SIZE, .text_align = LUA_DISPLAY_ALIGN_START,
        .text_baseline = LUA_DISPLAY_BASELINE_ALPHABETIC, .smoothing = true,
    };
}

/* Copy the references of one state level to another; the context is at index 1. */
static void copy_slots(lua_State *L, int from, int to)
{
    for (int kind = 0; kind < SLOT_COUNT; ++kind) {
        lua_getiuservalue(L, 1, slot(from, (slot_kind_t)kind));
        lua_setiuservalue(L, 1, slot(to, (slot_kind_t)kind));
    }
}

static void clear_slots(lua_State *L, int index, int level)
{
    for (int kind = 0; kind < SLOT_COUNT; ++kind) {
        lua_pushnil(L);
        lua_setiuservalue(L, index, slot(level, (slot_kind_t)kind));
    }
}

int lua_display_context_get(lua_State *L, bool owner_is_screen, void *owner)
{
    const char *type = luaL_checkstring(L, 2);
    if (strcmp(type, CONTEXT_TYPE_2D) != 0) {
        return luaL_error(L, "display getContext supports only \"" CONTEXT_TYPE_2D "\"");
    }
    if (lua_getiuservalue(L, 1, OWNER_UV_CONTEXT) == LUA_TUSERDATA) {
        return 1;
    }
    lua_pop(L, 1);
    lua_display_context_t *ctx = lua_newuserdatauv(L, sizeof(*ctx), CONTEXT_USER_VALUES);
    memset(ctx, 0, sizeof(*ctx));
    ctx->owner_is_screen = owner_is_screen;
    ctx->owner = owner;
    default_state(&ctx->state);
    luaL_setmetatable(L, LUA_DISPLAY_CONTEXT_MT);
    esp_err_t err = lua_display_path_init(L, &ctx->path);
    if (err != ESP_OK) {
        return lua_display_error(L, "getContext", err);
    }
    lua_pushvalue(L, 1);
    lua_setiuservalue(L, -2, CONTEXT_UV_OWNER);
    lua_pushvalue(L, -1);
    lua_setiuservalue(L, 1, OWNER_UV_CONTEXT);
    return 1;
}

void lua_display_context_frame_reset(lua_State *L, int owner_index)
{
    if (lua_getiuservalue(L, owner_index, OWNER_UV_CONTEXT) != LUA_TUSERDATA) {
        lua_pop(L, 1);
        return;
    }
    lua_display_context_t *ctx = lua_touserdata(L, -1);
    for (int level = 1; level <= ctx->depth; ++level) {
        clear_slots(L, lua_gettop(L), level);
    }
    ctx->depth = 0;
    lua_display_path_clear(&ctx->path);
    lua_pop(L, 1);
}

static int context_gc(lua_State *L)
{
    lua_display_path_release(&lua_display_check_context(L, 1)->path);
    return 0;
}

/* Raise an unknown-name error suggesting methods and properties; the method table is upvalue 1. */
static int unknown_key(lua_State *L, const char *key, const char *kind)
{
    const char *names[NAME_LIST_MAX + 1];
    size_t count = 0;
    for (; s_props[count]; ++count) {
        names[count] = s_props[count];
    }
    lua_pushnil(L);
    while (lua_next(L, lua_upvalueindex(1)) && count < NAME_LIST_MAX) {
        lua_pop(L, 1);
        names[count++] = lua_tostring(L, -1);
    }
    names[count] = NULL;
    return lua_display_unknown_name(L, "context", kind, key ? key : "?", names, false);
}

static int find_prop(lua_State *L, int index)
{
    if (lua_type(L, index) != LUA_TSTRING) {
        return -1;
    }
    const char *key = lua_tostring(L, index);
    for (int i = 0; i < PROP_COUNT; ++i) {
        if (strcmp(s_props[i], key) == 0) {
            return i;
        }
    }
    return -1;
}

static void push_style(lua_State *L, const lua_display_style_t *style, slot_kind_t kind)
{
    if (style->gradient) {
        lua_getiuservalue(L, 1, slot(0, kind));
    } else {
        lua_display_push_color(L, style->color);
    }
}

/* Methods first, then properties. */
static int context_index(lua_State *L)
{
    lua_pushvalue(L, 2);
    if (lua_rawget(L, lua_upvalueindex(1)) != LUA_TNIL) {
        return 1;
    }
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    const lua_display_context_state_t *s = &ctx->state;
    switch (find_prop(L, 2)) {
    case PROP_FILL_STYLE:
        push_style(L, &s->fill, SLOT_FILL);
        break;
    case PROP_STROKE_STYLE:
        push_style(L, &s->stroke, SLOT_STROKE);
        break;
    case PROP_LINE_WIDTH:
        lua_pushnumber(L, s->line_width);
        break;
    case PROP_LINE_CAP:
        lua_pushstring(L, s_caps[s->cap]);
        break;
    case PROP_LINE_JOIN:
        lua_pushstring(L, s_joins[s->join]);
        break;
    case PROP_GLOBAL_ALPHA:
        lua_pushnumber(L, s->alpha);
        break;
    case PROP_FONT:
        lua_display_font_push_name(L, s->font, s->font_size);
        break;
    case PROP_TEXT_ALIGN:
        lua_pushstring(L, s_aligns[s->text_align]);
        break;
    case PROP_TEXT_BASELINE:
        lua_pushstring(L, s_baselines[s->text_baseline]);
        break;
    case PROP_SMOOTHING:
        lua_pushboolean(L, s->smoothing);
        break;
    case PROP_CANVAS:
        lua_getiuservalue(L, 1, CONTEXT_UV_OWNER);
        break;
    default:
        return unknown_key(L, lua_tostring(L, 2), "field");
    }
    return 1;
}

static void set_style(lua_State *L, lua_display_context_t *ctx, lua_display_style_t *style, slot_kind_t kind,
                      const char *name)
{
    lua_display_gradient_t *gradient = lua_display_test_gradient(L, 3);
    if (gradient) {
        style->gradient = gradient;
        lua_pushvalue(L, 3);
    } else {
        style->color = lua_display_check_color(L, 3, name);
        style->gradient = NULL;
        lua_pushnil(L);
    }
    lua_setiuservalue(L, 1, slot(0, kind));
    ctx->faded_source = NULL;
}

static int context_newindex(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    lua_display_context_state_t *s = &ctx->state;
    int prop = find_prop(L, 2);
    switch (prop) {
    case PROP_FILL_STYLE:
        set_style(L, ctx, &s->fill, SLOT_FILL, "fillStyle");
        break;
    case PROP_STROKE_STYLE:
        set_style(L, ctx, &s->stroke, SLOT_STROKE, "strokeStyle");
        break;
    case PROP_LINE_WIDTH: {
        float width = lua_display_check_float(L, 3, "lineWidth");
        if (!(width > 0)) {
            return luaL_error(L, "display lineWidth must be positive");
        }
        s->line_width = width;
        break;
    }
    case PROP_LINE_CAP:
        s->cap = (canvas2d_cap_t)lua_display_check_option(L, 3, "lineCap", s_caps);
        break;
    case PROP_LINE_JOIN:
        s->join = (canvas2d_join_t)lua_display_check_option(L, 3, "lineJoin", s_joins);
        break;
    case PROP_GLOBAL_ALPHA: {
        float alpha = lua_display_check_float(L, 3, "globalAlpha");
        if (alpha < 0 || alpha > 1) {
            return luaL_error(L, "display globalAlpha must be in [0, 1]");
        }
        s->alpha = alpha;
        s->alpha8 = (uint8_t)lroundf(alpha * ALPHA_SCALE);
        break;
    }
    case PROP_FONT: {
        int size;
        lua_display_font_t *font = lua_display_font_parse(L, 3, &size);
        lua_setiuservalue(L, 1, slot(0, SLOT_FONT));
        s->font = font;
        s->font_size = size;
        break;
    }
    case PROP_TEXT_ALIGN:
        s->text_align = (lua_display_text_align_t)lua_display_check_option(L, 3, "textAlign", s_aligns);
        break;
    case PROP_TEXT_BASELINE:
        s->text_baseline = (lua_display_text_baseline_t)lua_display_check_option(L, 3, "textBaseline", s_baselines);
        break;
    case PROP_SMOOTHING:
        luaL_checktype(L, 3, LUA_TBOOLEAN);
        s->smoothing = lua_toboolean(L, 3);
        break;
    case PROP_CANVAS:
        return luaL_error(L, "display context canvas is read-only");
    default:
        return unknown_key(L, lua_tostring(L, 2), "property");
    }
    return 0;
}

static int context_save(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    if (ctx->depth == CANVAS2D_STATE_DEPTH) {
        return luaL_error(L, "display save() nests at most %d states", CANVAS2D_STATE_DEPTH);
    }
    esp_err_t err = canvas2d_save(canvas);
    if (err != ESP_OK) {
        return lua_display_error(L, "save", err);
    }
    ctx->saved[ctx->depth++] = ctx->state;
    copy_slots(L, 0, ctx->depth);
    return 0;
}

static int context_restore(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    if (ctx->depth == 0) {
        return 0;
    }
    esp_err_t err = canvas2d_restore(lua_display_context_canvas(L, ctx));
    if (err != ESP_OK) {
        return lua_display_error(L, "restore", err);
    }
    ctx->state = ctx->saved[--ctx->depth];
    copy_slots(L, ctx->depth + 1, 0);
    clear_slots(L, 1, ctx->depth + 1);
    ctx->faded_source = NULL;
    return 0;
}

static void check_floats(lua_State *L, int first, const char *const names[], int count, float *out)
{
    for (int i = 0; i < count; ++i) {
        out[i] = lua_display_check_float(L, first + i, names[i]);
    }
}

static int transform_result(lua_State *L, const char *operation, esp_err_t err)
{
    return err == ESP_OK ? 0 : lua_display_error(L, operation, err);
}

static int context_translate(lua_State *L)
{
    float x = lua_display_check_float(L, 2, "x"), y = lua_display_check_float(L, 3, "y");
    return transform_result(L, "translate", canvas2d_translate(lua_display_check_canvas(L), x, y));
}

static int context_scale(lua_State *L)
{
    float x = lua_display_check_float(L, 2, "x");
    float y = lua_isnoneornil(L, 3) ? x : lua_display_check_float(L, 3, "y");
    return transform_result(L, "scale", canvas2d_scale(lua_display_check_canvas(L), x, y));
}

static int context_rotate(lua_State *L)
{
    float angle = lua_display_check_float(L, 2, "angle");
    return transform_result(L, "rotate", canvas2d_rotate(lua_display_check_canvas(L), angle));
}

static void check_matrix(lua_State *L, canvas2d_affine_t *m)
{
    static const char *const names[] = {"a", "b", "c", "d", "e", "f"};
    float v[6];
    check_floats(L, 2, names, 6, v);
    *m = (canvas2d_affine_t) {
        v[0], v[1], v[2], v[3], v[4], v[5]
    };
}

static int context_transform(lua_State *L)
{
    canvas2d_affine_t m;
    check_matrix(L, &m);
    return transform_result(L, "transform", canvas2d_transform(lua_display_check_canvas(L), &m));
}

static int context_set_transform(lua_State *L)
{
    canvas2d_affine_t m = {.a = 1, .d = 1};
    if (lua_gettop(L) > 1) {
        check_matrix(L, &m);
    }
    return transform_result(L, "setTransform", canvas2d_set_transform(lua_display_check_canvas(L), &m));
}

static int context_reset_transform(lua_State *L)
{
    const canvas2d_affine_t identity = {.a = 1, .d = 1};
    return transform_result(L, "resetTransform", canvas2d_set_transform(lua_display_check_canvas(L), &identity));
}

static int context_get_transform(lua_State *L)
{
    canvas2d_affine_t m;
    esp_err_t err = canvas2d_get_transform(lua_display_check_canvas(L), &m);
    if (err != ESP_OK) {
        return lua_display_error(L, "getTransform", err);
    }
    const float v[] = {m.a, m.b, m.c, m.d, m.e, m.f};
    for (size_t i = 0; i < sizeof(v) / sizeof(v[0]); ++i) {
        lua_pushnumber(L, v[i]);
    }
    return (int)(sizeof(v) / sizeof(v[0]));
}

/* Map a canvas pixel position, such as a touch point, back to user coordinates. */
static int context_to_user(lua_State *L)
{
    float x = lua_display_check_float(L, 2, "x"), y = lua_display_check_float(L, 3, "y");
    canvas2d_affine_t m;
    esp_err_t err = canvas2d_get_transform(lua_display_check_canvas(L), &m);
    if (err != ESP_OK) {
        return lua_display_error(L, "toUser", err);
    }
    float det = m.a * m.d - m.b * m.c, dx = x - m.e, dy = y - m.f;
    lua_pushnumber(L, (m.d * dx - m.c * dy) / det);
    lua_pushnumber(L, (m.a * dy - m.b * dx) / det);
    return 2;
}

/* x, y, width and height at arguments 2..5, with negative sizes extending left or up. */
static void check_rect(lua_State *L, float r[4])
{
    static const char *const names[] = {"x", "y", "width", "height"};
    check_floats(L, 2, names, 4, r);
    if (r[2] < 0) {
        r[0] += r[2];
        r[2] = -r[2];
    }
    if (r[3] < 0) {
        r[1] += r[3];
        r[3] = -r[3];
    }
}

static int draw_result(lua_State *L, const char *operation, esp_err_t err)
{
    return err == ESP_OK ? 0 : lua_display_error(L, operation, err);
}

static int context_fill_rect(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    float r[4];
    check_rect(L, r);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fillRect", canvas2d_fill_rect(canvas, r[0], r[1], r[2], r[3], &paint));
}

/* Bevel joins have no rectangle primitive, so they stroke a temporary path. */
static esp_err_t stroke_rect_path(lua_State *L, canvas2d_handle_t canvas, const float r[4],
                                  const canvas2d_paint_t *paint)
{
    lua_display_path_t path;
    esp_err_t err = lua_display_path_init(L, &path);
    if (err != ESP_OK) {
        return err;
    }
    err = canvas2d_path_move_to(path.handle, r[0], r[1]);
    err = err == ESP_OK ? canvas2d_path_line_to(path.handle, r[0] + r[2], r[1]) : err;
    err = err == ESP_OK ? canvas2d_path_line_to(path.handle, r[0] + r[2], r[1] + r[3]) : err;
    err = err == ESP_OK ? canvas2d_path_line_to(path.handle, r[0], r[1] + r[3]) : err;
    if (err == ESP_OK) {
        canvas2d_path_close(path.handle);
        err = canvas2d_stroke_path(canvas, path.handle, paint);
    }
    lua_display_path_release(&path);
    return err;
}

/* Strokes are centered on the edges; the primitives stroke inside, so the box grows by half the width. */
static int context_stroke_rect(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    float r[4];
    check_rect(L, r);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if ((r[2] == 0 && r[3] == 0) || !lua_display_context_paint(ctx, true, &paint)) {
        return 0;
    }
    float half = paint.width * 0.5f;
    esp_err_t err;
    if (r[2] == 0 || r[3] == 0) {
        /* A rectangle with one zero side is a line that turns back on itself: joins become its ends. */
        paint.cap = paint.join == CANVAS2D_JOIN_ROUND ? CANVAS2D_CAP_ROUND : CANVAS2D_CAP_BUTT;
        err = canvas2d_line(canvas, r[0], r[1], r[0] + r[2], r[1] + r[3], &paint);
    } else if (paint.join == CANVAS2D_JOIN_BEVEL) {
        err = stroke_rect_path(L, canvas, r, &paint);
    } else {
        float radius = paint.join == CANVAS2D_JOIN_ROUND ? half : 0;
        err = canvas2d_stroke_round_rect(canvas, r[0] - half, r[1] - half, r[2] + paint.width, r[3] + paint.width,
                                         radius, &paint);
    }
    return draw_result(L, "strokeRect", err);
}

static int context_clear_rect(lua_State *L)
{
    float r[4];
    check_rect(L, r);
    const canvas2d_color_t transparent = {0};
    return draw_result(L, "clearRect", canvas2d_clear_rect(lua_display_check_canvas(L), r[0], r[1], r[2], r[3],
                                                           transparent));
}

static int context_begin_path(lua_State *L)
{
    lua_display_path_clear(&lua_display_check_context(L, 1)->path);
    return 0;
}

/* fill([path][, fillRule]), stroke([path]) and clip([path][, fillRule]) take an optional Path2D first. */
static lua_display_path_t *path_argument(lua_State *L, lua_display_context_t *ctx, bool fill_rule)
{
    lua_display_path_t *path = lua_display_test_path(L, 2);
    int rule = path ? 3 : 2;
    if (fill_rule && !lua_isnoneornil(L, rule) &&
            lua_display_check_option(L, rule, "fill rule", s_fill_rules) != 0) {
        luaL_error(L, "display supports only the \"nonzero\" fill rule");
    }
    return path ? path : &ctx->path;
}

static int context_fill(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    lua_display_path_t *path = path_argument(L, ctx, true);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fill", canvas2d_fill_path(canvas, path->handle, &paint));
}

static int context_stroke(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    lua_display_path_t *path = path_argument(L, ctx, false);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, true, &paint)) {
        return 0;
    }
    return draw_result(L, "stroke", canvas2d_stroke_path(canvas, path->handle, &paint));
}

static int context_clip(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    const lua_display_path_t *path = path_argument(L, ctx, true);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    if (path->shape == LUA_DISPLAY_PATH_OTHER) {
        return luaL_error(L, "display clip() supports only a path holding a single rect()");
    }
    float r[4] = {0};
    if (path->shape == LUA_DISPLAY_PATH_RECT) {
        memcpy(r, path->rect, sizeof(r));
        if (r[2] < 0) {
            r[0] += r[2];
            r[2] = -r[2];
        }
        if (r[3] < 0) {
            r[1] += r[3];
            r[3] = -r[3];
        }
    }
    return draw_result(L, "clip", canvas2d_clip(canvas, r[0], r[1], r[2], r[3]));
}

static int context_create_linear_gradient(lua_State *L)
{
    static const char *const names[] = {"x0", "y0", "x1", "y1"};
    float v[4];
    (void)lua_display_check_context(L, 1);
    check_floats(L, 2, names, 4, v);
    lua_display_push_linear_gradient(L, v[0], v[1], v[2], v[3]);
    return 1;
}

static int context_create_radial_gradient(lua_State *L)
{
    static const char *const names[] = {"x0", "y0", "r0", "x1", "y1", "r1"};
    float v[6];
    (void)lua_display_check_context(L, 1);
    check_floats(L, 2, names, 6, v);
    if (v[2] < 0 || v[5] < 0) {
        return luaL_error(L, "display radial gradient radii must not be negative");
    }
    if (v[0] != v[3] || v[1] != v[4] || v[2] != 0) {
        return luaL_error(L, "display supports only radial gradients from the center point of the outer circle");
    }
    lua_display_push_radial_gradient(L, v[3], v[4], v[5]);
    return 1;
}

static int context_fill_circle(lua_State *L)
{
    static const char *const names[] = {"x", "y", "radius"};
    float v[3];
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    check_floats(L, 2, names, 3, v);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fillCircle", canvas2d_fill_circle(canvas, v[0], v[1], v[2], &paint));
}

static int context_stroke_circle(lua_State *L)
{
    static const char *const names[] = {"x", "y", "radius"};
    float v[3];
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    check_floats(L, 2, names, 3, v);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!(v[2] > 0) || !lua_display_context_paint(ctx, true, &paint)) {
        return 0;
    }
    float outer = v[2] + paint.width * 0.5f;
    return draw_result(L, "strokeCircle", canvas2d_stroke_circle(canvas, v[0], v[1], outer, &paint));
}

static int context_fill_round_rect(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    float r[4];
    check_rect(L, r);
    float radius = lua_display_check_float(L, 6, "radius");
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fillRoundRect", canvas2d_fill_round_rect(canvas, r[0], r[1], r[2], r[3], radius, &paint));
}

static int context_stroke_round_rect(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    float r[4];
    check_rect(L, r);
    float radius = lua_display_check_float(L, 6, "radius");
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, true, &paint)) {
        return 0;
    }
    float half = paint.width * 0.5f;
    esp_err_t err = canvas2d_stroke_round_rect(canvas, r[0] - half, r[1] - half, r[2] + paint.width,
                                               r[3] + paint.width, radius > 0 ? radius + half : 0, &paint);
    return draw_result(L, "strokeRoundRect", err);
}

static int context_fill_shadow(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    float r[4];
    check_rect(L, r);
    float radius = lua_display_check_float(L, 6, "radius"), blur = lua_display_check_float(L, 7, "blur");
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fillShadow", canvas2d_fill_shadow(canvas, r[0], r[1], r[2], r[3], radius, blur, &paint));
}

static int context_stroke_arc(lua_State *L)
{
    static const char *const names[] = {"x", "y", "radius", "startAngle", "endAngle"};
    float v[5];
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    check_floats(L, 2, names, 5, v);
    bool ccw = lua_toboolean(L, 7);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, true, &paint)) {
        return 0;
    }
    /* A counter-clockwise arc covers the clockwise sweep from its end angle to its start angle. */
    float start = ccw ? v[4] : v[3], end = ccw ? v[3] : v[4];
    return draw_result(L, "strokeArc", canvas2d_arc(canvas, v[0], v[1], v[2], start, end, &paint));
}

static int context_line(lua_State *L)
{
    static const char *const names[] = {"x0", "y0", "x1", "y1"};
    float v[4];
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    check_floats(L, 2, names, 4, v);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, true, &paint)) {
        return 0;
    }
    return draw_result(L, "line", canvas2d_line(canvas, v[0], v[1], v[2], v[3], &paint));
}

static int context_fill_triangle(lua_State *L)
{
    static const char *const names[] = {"x1", "y1", "x2", "y2", "x3", "y3"};
    float v[6];
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    check_floats(L, 2, names, 6, v);
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fillTriangle", canvas2d_fill_polygon(canvas, v, 3, &paint));
}

static int context_fill_polygon(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    size_t n = (size_t)lua_rawlen(L, 2);
    if (n < 6 || n % 2) {
        return luaL_error(L, "display polygon needs at least 3 points as {x1, y1, x2, y2, ...}");
    }
    if (n / 2 > CANVAS2D_PATH_MAX_POINTS) {
        return luaL_error(L, "display polygon has more than %d points", CANVAS2D_PATH_MAX_POINTS);
    }
    /* Allocate before resolving the canvas: a collection here may run finalizers that end the frame. */
    float *xy = lua_newuserdatauv(L, n * sizeof(*xy), 0);
    for (size_t i = 0; i < n; ++i) {
        lua_rawgeti(L, 2, (lua_Integer)i + 1);
        xy[i] = lua_display_check_float(L, -1, "polygon coordinate");
        lua_pop(L, 1);
    }
    canvas2d_handle_t canvas = lua_display_context_canvas(L, ctx);
    canvas2d_paint_t paint;
    if (!lua_display_context_paint(ctx, false, &paint)) {
        return 0;
    }
    return draw_result(L, "fillPolygon", canvas2d_fill_polygon(canvas, xy, n / 2, &paint));
}

static const luaL_Reg s_context_methods[] = {
    {"save", context_save}, {"restore", context_restore}, {"translate", context_translate},
    {"scale", context_scale}, {"rotate", context_rotate}, {"transform", context_transform},
    {"setTransform", context_set_transform}, {"resetTransform", context_reset_transform},
    {"getTransform", context_get_transform}, {"toUser", context_to_user}, {"fillRect", context_fill_rect},
    {"strokeRect", context_stroke_rect}, {"clearRect", context_clear_rect}, {"beginPath", context_begin_path},
    {"fill", context_fill}, {"stroke", context_stroke}, {"clip", context_clip},
    {"createLinearGradient", context_create_linear_gradient},
    {"createRadialGradient", context_create_radial_gradient}, {"fillCircle", context_fill_circle},
    {"strokeCircle", context_stroke_circle}, {"fillRoundRect", context_fill_round_rect},
    {"strokeRoundRect", context_stroke_round_rect}, {"fillShadow", context_fill_shadow},
    {"strokeArc", context_stroke_arc}, {"line", context_line}, {"fillTriangle", context_fill_triangle},
    {"fillPolygon", context_fill_polygon}, {"drawMesh", lua_display_draw_mesh},
    {NULL, NULL},
};

void lua_display_context_open(lua_State *L)
{
    if (!luaL_newmetatable(L, LUA_DISPLAY_CONTEXT_MT)) {
        lua_pop(L, 1);
        return;
    }
    int mt = lua_gettop(L);
    lua_pushcfunction(L, context_gc);
    lua_setfield(L, mt, "__gc");
    lua_newtable(L);
    luaL_setfuncs(L, s_context_methods, 0);
    luaL_setfuncs(L, lua_display_path_methods, 0);
    luaL_setfuncs(L, lua_display_text_methods, 0);
    lua_display_image_add_methods(L);
    /* The profiler patches this table in place; both metamethods read it as their upvalue. */
    lua_pushvalue(L, -1);
    lua_setfield(L, mt, LUA_DISPLAY_CONTEXT_METHODS_FIELD);
    lua_pushvalue(L, -1);
    lua_pushcclosure(L, context_index, 1);
    lua_setfield(L, mt, "__index");
    lua_pushcclosure(L, context_newindex, 1);
    lua_setfield(L, mt, "__newindex");
    lua_pop(L, 1);
}
