/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_lvgl_private.h"
#include "lua_image.h"
#include "lua_module_display.h"
#include "src/misc/cache/instance/lv_image_cache.h"

typedef struct {
    const uint8_t *pixels;
    size_t row_bytes;
    uint32_t width;
    uint32_t height;
    lv_color_format_t format;
    bool swap_rb;
} image_pixels_t;

typedef struct {
    lv_image_dsc_t *dsc;
} lua_lvgl_image_ext_t;

static void image_free_dsc(lv_image_dsc_t *dsc)
{
    if (!dsc) {
        return;
    }
    lv_image_cache_drop(dsc);
    free((void *)dsc->data);
    free(dsc);
}

static void image_ext_free(void *ext)
{
    lua_lvgl_image_ext_t *img_ext = (lua_lvgl_image_ext_t *)ext;

    if (!img_ext) {
        return;
    }
    image_free_dsc(img_ext->dsc);
    img_ext->dsc = NULL;
    free(img_ext);
}

static lv_image_dsc_t *image_alloc(lv_color_format_t format, uint32_t width, uint32_t height)
{
    uint32_t stride = lv_draw_buf_width_to_stride(width, format);
    if (stride > UINT16_MAX || (size_t)height > SIZE_MAX / stride || (size_t)height > UINT32_MAX / stride) {
        return NULL;
    }
    size_t size = (size_t)stride * (size_t)height;
    lv_image_dsc_t *dsc = calloc(1, sizeof(*dsc));
    uint8_t *data = malloc(size);
    if (!dsc || !data) {
        free(dsc);
        free(data);
        ESP_LOGE("lua_lvgl", "Image allocation failed (%zu bytes)", size);
        return NULL;
    }
    dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
    dsc->header.cf = format;
    dsc->header.w = width;
    dsc->header.h = height;
    dsc->header.stride = stride;
    dsc->data_size = (uint32_t)size;
    dsc->data = data;
    return dsc;
}

static void image_copy(const lv_image_dsc_t *dsc, const image_pixels_t *src, const lv_area_t *area)
{
    size_t pixel_size = lv_color_format_get_size(src->format);
    size_t bytes = (size_t)lv_area_get_width(area) * pixel_size;
    if (!src->swap_rb && area->x1 == 0 && (uint32_t)lv_area_get_width(area) == src->width && src->row_bytes == dsc->header.stride) {
        size_t offset = (size_t)area->y1 * src->row_bytes;
        memcpy((uint8_t *)dsc->data + offset, src->pixels + offset,
               (size_t)lv_area_get_height(area) * src->row_bytes);
        return;
    }
    for (int32_t y = area->y1; y <= area->y2; y++) {
        const uint8_t *in = src->pixels + (size_t)y * src->row_bytes + (size_t)area->x1 * pixel_size;
        uint8_t *out = (uint8_t *)dsc->data + (size_t)y * dsc->header.stride + (size_t)area->x1 * pixel_size;
        if (!src->swap_rb) {
            memcpy(out, in, bytes);
            continue;
        }
        // LVGL stores RGB and straight ARGB as BGR and BGRA bytes, respectively.
        for (size_t i = 0; i < bytes; i += pixel_size) {
            out[i] = in[i + 2];
            out[i + 1] = in[i + 1];
            out[i + 2] = in[i];
            if (pixel_size == 4) {
                out[i + 3] = in[i + 3];
            }
        }
    }
}

static void image_invalidate(lv_obj_t *obj, const lv_image_dsc_t *dsc, const lv_area_t *area)
{
    lv_image_align_t align = lv_image_get_inner_align(obj);
    if (lv_image_get_rotation(obj) != 0 || lv_image_get_scale_x(obj) != LV_SCALE_NONE ||
            lv_image_get_scale_y(obj) != LV_SCALE_NONE || align >= _LV_IMAGE_ALIGN_AUTO_TRANSFORM) {
        lv_obj_invalidate(obj);
        return;
    }
    lv_area_t coords, placed;
    lv_obj_get_coords(obj, &coords);
    lv_area_set(&placed, coords.x1, coords.y1, coords.x1 + (int32_t)dsc->header.w - 1, coords.y1 + (int32_t)dsc->header.h - 1);
    lv_area_align(&coords, &placed, (lv_align_t)align, lv_image_get_offset_x(obj), lv_image_get_offset_y(obj));
    lv_area_t dirty = {placed.x1 + area->x1, placed.y1 + area->y1, placed.x1 + area->x2, placed.y1 + area->y2};
    lv_obj_invalidate_area(obj, &dirty);
}

static bool image_matches(lv_obj_t *obj, const lv_image_dsc_t *dsc, const image_pixels_t *src)
{
    return dsc && lv_image_get_src(obj) == dsc && dsc->header.cf == src->format && dsc->header.w == src->width &&
           dsc->header.h == src->height;
}

static const char *image_replace(lv_obj_t *obj, lua_lvgl_obj_record_t *record, const image_pixels_t *src)
{
    const lv_area_t full = {0, 0, (int32_t)src->width - 1, (int32_t)src->height - 1};
    lua_lvgl_image_ext_t *img_ext = (lua_lvgl_image_ext_t *)record->ext;
    lv_image_dsc_t *dsc = img_ext ? img_ext->dsc : NULL;

    if (image_matches(obj, dsc, src)) {
        image_copy(dsc, src, &full);
        lv_image_cache_drop(dsc);
        image_invalidate(obj, dsc, &full);
        return NULL;
    }

    dsc = image_alloc(src->format, src->width, src->height);
    if (!dsc) {
        return "lvgl image allocation failed";
    }
    lv_image_header_t header;
    if (lv_image_decoder_get_info(dsc, &header) != LV_RESULT_OK) {
        image_free_dsc(dsc);
        ESP_LOGE("lua_lvgl", "Raw image format rejected (%d)", (int)src->format);
        return "lvgl raw image format not supported";
    }
    if (!img_ext) {
        img_ext = calloc(1, sizeof(*img_ext));
        if (!img_ext) {
            image_free_dsc(dsc);
            return "lvgl image allocation failed";
        }
        lua_lvgl_record_set_ext(record, img_ext, image_ext_free);
    }
    image_copy(dsc, src, &full);
    lv_image_set_src(obj, dsc);
    image_free_dsc(img_ext->dsc);
    img_ext->dsc = dsc;
    return NULL;
}

static const char *image_update(lv_obj_t *obj, lua_lvgl_obj_record_t *record, const image_pixels_t *src, const lv_area_t *area)
{
    lua_lvgl_image_ext_t *img_ext = (lua_lvgl_image_ext_t *)record->ext;
    lv_image_dsc_t *dsc = img_ext ? img_ext->dsc : NULL;

    if (!image_matches(obj, dsc, src)) {
        return "set_pixels rect needs a current image with the source's size and format; call set_pixels(source) first";
    }
    image_copy(dsc, src, area);
    lv_image_cache_drop(dsc);
    image_invalidate(obj, dsc, area);
    return NULL;
}

static bool image_surface_format(canvas2d_image_format_t format, lv_color_format_t *out)
{
    switch (format) {
    case CANVAS2D_IMAGE_RGB565:
        *out = LV_COLOR_FORMAT_RGB565;
        return true;
    case CANVAS2D_IMAGE_BGR888:
        *out = LV_COLOR_FORMAT_RGB888;
        return true;
    case CANVAS2D_IMAGE_ARGB8888:
        *out = LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED;
        return true;
    default:
        return false;
    }
}

static void image_check_source(lua_State *L, int index, image_pixels_t *out)
{
    canvas2d_image_t surface;
    size_t bytes;
    esp_err_t err = lua_display_borrow_surface(L, index, &surface);
    if (err == ESP_ERR_INVALID_STATE) {
        luaL_argerror(L, index, "display OffscreenCanvas is closed");
    }
    if (err == ESP_OK) {
        luaL_argcheck(L, image_surface_format(surface.format, &out->format), index, "unsupported OffscreenCanvas format");
        out->pixels = surface.pixels;
        out->width = (uint32_t)surface.width;
        out->height = (uint32_t)surface.height;
        out->row_bytes = surface.stride ? surface.stride : out->width * lv_color_format_get_size(out->format);
        bytes = surface.length;
    } else {
        lua_image_frame_borrow_t frame;
        err = lua_image_borrow_frame(L, index, &frame);
        if (err == ESP_ERR_INVALID_ARG) {
            luaL_typeerror(L, index, "image.frame or display OffscreenCanvas");
        }
        luaL_argcheck(L, err == ESP_OK, index, "image.frame is released");
        if (frame.format == LUA_IMAGE_FORMAT_RGB565LE) {
            out->format = LV_COLOR_FORMAT_RGB565;
        } else if (frame.format == LUA_IMAGE_FORMAT_BGR888 || frame.format == LUA_IMAGE_FORMAT_RGB888) {
            out->format = LV_COLOR_FORMAT_RGB888;
            out->swap_rb = frame.format == LUA_IMAGE_FORMAT_RGB888;
        } else if (frame.format == LUA_IMAGE_FORMAT_RGBA8888) {
            out->format = LV_COLOR_FORMAT_ARGB8888;
            out->swap_rb = true;
        } else {
            luaL_error(L, "set_pixels needs an RGBP, BGR3, RGB3 or RGBA frame, got %s; use image.convert(frame, image.RGB565)",
                       frame.info.pixel_format);
        }
        out->pixels = frame.data;
        out->width = (uint32_t)frame.info.width;
        out->height = (uint32_t)frame.info.height;
        out->row_bytes = (size_t)out->width * lv_color_format_get_size(out->format);
        bytes = frame.bytes;
    }
    luaL_argcheck(L, out->width > 0 && out->width <= UINT16_MAX && out->height > 0 && out->height <= UINT16_MAX, index,
                  "image size out of range");
    luaL_argcheck(L, bytes >= out->row_bytes * out->height, index, "image data is shorter than its size");
}

static void image_check_rect_keys(lua_State *L, int index)
{
    static const char *const keys[] = {"x", "y", "w", "h"};
    lua_pushnil(L);
    while (lua_next(L, index)) {
        lua_pop(L, 1);
        bool known = false;
        for (size_t i = 0; lua_type(L, -1) == LUA_TSTRING && !known && i < sizeof(keys) / sizeof(keys[0]); i++) {
            known = strcmp(lua_tostring(L, -1), keys[i]) == 0;
        }
        if (!known) {
            luaL_error(L, "set_pixels rect has unknown field %s", luaL_tolstring(L, -1, NULL));
        }
    }
}

static int image_check_rect(lua_State *L, int index, const char *field, int fallback, int min, int max)
{
    lua_pushstring(L, field);
    lua_rawget(L, index);
    lua_Integer value = fallback;
    if (!lua_isnil(L, -1)) {
        if (!lua_isinteger(L, -1)) {
            return luaL_error(L, "set_pixels rect.%s must be an integer", field);
        }
        value = lua_tointeger(L, -1);
    }
    lua_pop(L, 1);
    if (value < min || value > max) {
        return luaL_error(L, "set_pixels rect.%s must be in [%d, %d]", field, min, max);
    }
    return (int)value;
}

int lua_lvgl_image_set_pixels(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    image_pixels_t src = {0};
    image_check_source(L, 2, &src);
    bool partial = !lua_isnoneornil(L, 3);
    lv_area_t area = {0};
    if (partial) {
        int width = (int)src.width, height = (int)src.height;
        luaL_checktype(L, 3, LUA_TTABLE);
        image_check_rect_keys(L, 3);
        area.x1 = image_check_rect(L, 3, "x", 0, 0, width - 1);
        area.y1 = image_check_rect(L, 3, "y", 0, 0, height - 1);
        area.x2 = area.x1 + image_check_rect(L, 3, "w", width - area.x1, 1, width - area.x1) - 1;
        area.y2 = area.y1 + image_check_rect(L, 3, "h", height - area.y1, 1, height - area.y1) - 1;
    }

    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);
    const char *error = partial ? image_update(obj, ud->record, &src, &area) : image_replace(obj, ud->record, &src);
    lua_lvgl_unlock(L);
    if (error) {
        return luaL_error(L, "%s", error);
    }
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_rotation(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer angle = luaL_checkinteger(L, 2) % 3600;
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);

    lv_image_set_rotation(obj, (int32_t)(angle < 0 ? angle + 3600 : angle));
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_pivot(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer x = luaL_checkinteger(L, 2);
    lua_Integer y = luaL_checkinteger(L, 3);
    luaL_argcheck(L, x >= INT16_MIN && x <= INT16_MAX, 2, "pivot x out of range");
    luaL_argcheck(L, y >= INT16_MIN && y <= INT16_MAX, 3, "pivot y out of range");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);

    lv_image_set_pivot(obj, (int32_t)x, (int32_t)y);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_scale(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer scale = luaL_checkinteger(L, 2);
    luaL_argcheck(L, scale > 0 && scale <= UINT16_MAX, 2, "scale must be in [1, 65535]");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);

    lv_image_set_scale(obj, (uint32_t)scale);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_scale_x(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer scale = luaL_checkinteger(L, 2);
    luaL_argcheck(L, scale > 0 && scale <= UINT16_MAX, 2, "scale_x must be in [1, 65535]");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);

    lv_image_set_scale_x(obj, (uint32_t)scale);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_scale_y(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    lua_Integer scale = luaL_checkinteger(L, 2);
    luaL_argcheck(L, scale > 0 && scale <= UINT16_MAX, 2, "scale_y must be in [1, 65535]");
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);

    lv_image_set_scale_y(obj, (uint32_t)scale);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_antialias(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    luaL_checktype(L, 2, LUA_TBOOLEAN);
    bool enabled = lua_toboolean(L, 2) != 0;
    lv_obj_t *obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);

    lv_image_set_antialias(obj, enabled);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}

int lua_lvgl_image_set_inner_align(lua_State *L)
{
    lua_lvgl_obj_ud_t *ud = lua_lvgl_check_ud(L, 1);
    const char *mode = luaL_checkstring(L, 2);
    lv_image_align_t align;
    lv_obj_t *obj;

    if (lua_lvgl_parse_image_align(mode, &align) != ESP_OK) {
        return luaL_error(L, "lvgl image inner_align is invalid");
    }
    obj = lua_lvgl_lock_object(L, ud, LUA_LVGL_OBJ_IMAGE);
    lv_image_set_inner_align(obj, align);
    lua_lvgl_unlock(L);
    lua_pushboolean(L, 1);
    return 1;
}
