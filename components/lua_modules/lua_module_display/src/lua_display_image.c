/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_display_image.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include "lauxlib.h"
#include "lua_display_context.h"
#include "lua_display_paint.h"
#include "lua_image.h"
#include "lua_module_display.h"

/* Stack layouts of the three drawImage() forms, counting the context. */
#define DRAW_IMAGE_ARGS_NATURAL 4
#define DRAW_IMAGE_ARGS_SIZED 6
#define DRAW_IMAGE_ARGS_SOURCE 10
/* Bounds source coordinates so that normalizing a negative size cannot overflow an int. */
#define DRAW_IMAGE_SOURCE_MAX (INT_MAX / 2)

static esp_err_t draw_source(canvas2d_handle_t canvas, const lua_display_image_draw_t *draw, const canvas2d_image_t *image)
{
    const canvas2d_image_options_t options = {
        .width = draw->natural ? 0 : draw->dw, .height = draw->natural ? 0 : draw->dh,
        .source_x = draw->sx, .source_y = draw->sy, .source_width = draw->sw, .source_height = draw->sh,
        .opacity = draw->opacity, .smooth = draw->smooth,
    };
    return canvas2d_draw_image(canvas, draw->dx, draw->dy, image, &options);
}

static esp_err_t draw_frame(lua_State *L, lua_display_context_t *ctx, const lua_display_image_draw_t *draw)
{
    bool rgb565 = lua_display_target_format(L) == CANVAS2D_FORMAT_RGB565;
    lua_image_frame_borrow_t frame;
    esp_err_t err = lua_image_borrow_frame(L, 2, &frame);
    if (err != ESP_OK) {
        return err == ESP_ERR_INVALID_ARG ? ESP_ERR_NOT_SUPPORTED : err;
    }
    if (frame.format == LUA_IMAGE_FORMAT_RGBA8888) {
        return draw_source(lua_display_context_canvas(L, ctx), draw, &(canvas2d_image_t) {
            .pixels = frame.data, .length = frame.bytes, .width = frame.info.width, .height = frame.info.height,
            .format = CANVAS2D_IMAGE_RGBA8888,
        });
    }
    lua_image_view_t view = {0};
    err = lua_image_get_view(L, 2, rgb565 ? LUA_IMAGE_FORMAT_RGB565LE : LUA_IMAGE_FORMAT_BGR888, &view);
    if (err != ESP_OK) {
        return err;
    }
    // Converting a frame may run a finalizer that closes the target. Never raise with an owned view.
    canvas2d_handle_t canvas = lua_display_active_canvas(ctx);
    if (!canvas) {
        lua_image_release_view(&view);
        (void)lua_display_context_canvas(L, ctx);
        return ESP_ERR_INVALID_STATE;
    }
    err = draw_source(canvas, draw, &(canvas2d_image_t) {
        .pixels = view.data, .length = view.bytes, .width = view.width, .height = view.height,
        .format = rgb565 ? CANVAS2D_IMAGE_RGB565 : CANVAS2D_IMAGE_BGR888,
    });
    lua_image_release_view(&view);
    return err;
}

static int check_source_int(lua_State *L, int index, const char *name)
{
    lua_Number value = luaL_checknumber(L, index);
    if (value != floor(value) || value < -DRAW_IMAGE_SOURCE_MAX || value > DRAW_IMAGE_SOURCE_MAX) {
        luaL_error(L, "display drawImage %s must be a whole number of pixels", name);
    }
    return (int)value;
}

/* Parse the destination and source rectangles; false when the draw covers nothing. */
static bool check_draw(lua_State *L, const lua_display_context_t *ctx, lua_display_image_draw_t *draw)
{
    int args = lua_gettop(L);
    *draw = (lua_display_image_draw_t) {
        .natural = args == DRAW_IMAGE_ARGS_NATURAL, .opacity = ctx->state.alpha8, .smooth = ctx->state.smoothing,
    };
    int dst = 3;
    if (args == DRAW_IMAGE_ARGS_SOURCE) {
        draw->sx = check_source_int(L, 3, "sx");
        draw->sy = check_source_int(L, 4, "sy");
        draw->sw = check_source_int(L, 5, "sw");
        draw->sh = check_source_int(L, 6, "sh");
        if (draw->sw < 0) {
            draw->sx += draw->sw;
            draw->sw = -draw->sw;
        }
        if (draw->sh < 0) {
            draw->sy += draw->sh;
            draw->sh = -draw->sh;
        }
        dst = 7;
    } else if (args != DRAW_IMAGE_ARGS_NATURAL && args != DRAW_IMAGE_ARGS_SIZED) {
        luaL_error(L, "display drawImage takes (image, dx, dy), (image, dx, dy, dw, dh) or "
                   "(image, sx, sy, sw, sh, dx, dy, dw, dh)");
    }
    draw->dx = lua_display_check_float(L, dst, "dx");
    draw->dy = lua_display_check_float(L, dst + 1, "dy");
    if (!draw->natural) {
        draw->dw = lua_display_check_float(L, dst + 2, "dw");
        draw->dh = lua_display_check_float(L, dst + 3, "dh");
        if (draw->dw < 0) {
            draw->dx += draw->dw;
            draw->dw = -draw->dw;
        }
        if (draw->dh < 0) {
            draw->dy += draw->dh;
            draw->dh = -draw->dh;
        }
    }
    bool empty_source = args == DRAW_IMAGE_ARGS_SOURCE && (draw->sw == 0 || draw->sh == 0);
    return !empty_source && (draw->natural || (draw->dw > 0 && draw->dh > 0)) && draw->opacity > 0;
}

static int draw_image(lua_State *L)
{
    lua_display_context_t *ctx = lua_display_check_context(L, 1);
    lua_display_image_draw_t draw;
    if (!check_draw(L, ctx, &draw)) {
        (void)lua_display_check_canvas(L);
        return 0;
    }
    canvas2d_image_t image;
    esp_err_t err = lua_display_borrow_surface(L, 2, &image);
    if (err == ESP_ERR_INVALID_STATE) {
        return luaL_error(L, "display OffscreenCanvas is closed");
    }
    if (err == ESP_OK) {
        if (lua_display_context_owns(L, 2)) {
            return luaL_error(L, "display cannot draw a canvas onto itself");
        }
        err = draw_source(lua_display_check_canvas(L), &draw, &image);
    } else {
        err = draw_frame(L, ctx, &draw);
        if (err == ESP_ERR_NOT_SUPPORTED) {
            return luaL_error(L, "display drawImage source must be an OffscreenCanvas or image frame");
        }
    }
    return err == ESP_OK ? 0 : lua_display_error(L, "drawImage", err);
}

static int blit(lua_State *L)
{
    static const char *const formats[] = {"rgb565", "bgr888", "rgb888", NULL};
    static const char *const fields[] = {"width", "height", "format", NULL};
    const lua_display_context_t *ctx = lua_display_check_context(L, 1);
    float x = lua_display_check_float(L, 2, "x"), y = lua_display_check_float(L, 3, "y");
    size_t bytes;
    luaL_checktype(L, 4, LUA_TSTRING);
    const uint8_t *pixels = (const uint8_t *)lua_tolstring(L, 4, &bytes);
    luaL_checktype(L, 5, LUA_TTABLE);
    lua_display_check_fields(L, 5, "blit", fields);
    int width = lua_display_field_int(L, 5, "width", 0), height = lua_display_field_int(L, 5, "height", 0);
    canvas2d_image_format_t format = (canvas2d_image_format_t)lua_display_field_option(L, 5, "format", formats, -1);
    if (width <= 0 || height <= 0) {
        return luaL_error(L, "display blit requires positive width and height");
    }
    size_t bpp = format == CANVAS2D_IMAGE_RGB565 ? 2 : 3;
    if ((size_t)width > SIZE_MAX / (size_t)height || (size_t)width * (size_t)height > SIZE_MAX / bpp ||
            bytes != (size_t)width * (size_t)height * bpp) {
        return luaL_error(L, "display blit byte length does not match dimensions");
    }
    canvas2d_image_t image = {.pixels = pixels, .length = bytes, .width = width, .height = height, .format = format};
    const canvas2d_image_options_t options = {.opacity = ctx->state.alpha8, .smooth = ctx->state.smoothing};
    esp_err_t err = canvas2d_draw_image(lua_display_check_canvas(L), x, y, &image, &options);
    return err == ESP_OK ? 0 : lua_display_error(L, "blit", err);
}

void lua_display_image_add_methods(lua_State *L)
{
    lua_pushcfunction(L, draw_image);
    lua_setfield(L, -2, "drawImage");
    lua_pushcfunction(L, blit);
    lua_setfield(L, -2, "blit");
}
