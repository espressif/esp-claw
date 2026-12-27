/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_format.h"

#include <string.h>

typedef struct {
    const char *name;
    const char *fourcc;
    uint8_t bytes_per_pixel;
} lua_image_format_desc_t;

static const lua_image_format_desc_t s_formats[LUA_IMAGE_FORMAT_COUNT] = {
    [LUA_IMAGE_FORMAT_RGB565LE] = {"RGB565LE", LUA_IMAGE_FOURCC_RGB565LE, 2},
    [LUA_IMAGE_FORMAT_RGB565BE] = {"RGB565BE", LUA_IMAGE_FOURCC_RGB565BE, 2},
    [LUA_IMAGE_FORMAT_RGB888] = {"RGB888", LUA_IMAGE_FOURCC_RGB888, 3},
    [LUA_IMAGE_FORMAT_RGBA8888] = {"RGBA8888", LUA_IMAGE_FOURCC_RGBA8888, 4},
    [LUA_IMAGE_FORMAT_BGR888] = {"BGR888", LUA_IMAGE_FOURCC_BGR888, 3},
    [LUA_IMAGE_FORMAT_GRAY8] = {"GRAY8", LUA_IMAGE_FOURCC_GRAY8, 1},
    [LUA_IMAGE_FORMAT_YUYV] = {"YUYV", LUA_IMAGE_FOURCC_YUYV, 2},
    [LUA_IMAGE_FORMAT_UYVY] = {"UYVY", LUA_IMAGE_FOURCC_UYVY, 2},
    [LUA_IMAGE_FORMAT_JPEG] = {"JPEG", LUA_IMAGE_FOURCC_JPEG, 0},
    [LUA_IMAGE_FORMAT_MJPEG] = {"MJPEG", LUA_IMAGE_FOURCC_MJPEG, 0},
};

static const lua_image_format_desc_t *lua_image_format_desc(lua_image_format_t format)
{
    return (unsigned)format < LUA_IMAGE_FORMAT_COUNT ? &s_formats[format] : NULL;
}

bool lua_image_format_from_fourcc(const char *fourcc, lua_image_format_t *out)
{
    if (fourcc == NULL || out == NULL) {
        return false;
    }
    if (strcmp(fourcc, LUA_IMAGE_FOURCC_Y800) == 0) {
        *out = LUA_IMAGE_FORMAT_GRAY8;
        return true;
    }
    for (int i = 0; i < LUA_IMAGE_FORMAT_COUNT; i++) {
        if (strcmp(fourcc, s_formats[i].fourcc) == 0) {
            *out = (lua_image_format_t)i;
            return true;
        }
    }
    return false;
}

const char *lua_image_format_fourcc(lua_image_format_t format)
{
    const lua_image_format_desc_t *desc = lua_image_format_desc(format);
    return desc ? desc->fourcc : NULL;
}

const char *lua_image_format_name(lua_image_format_t format)
{
    const lua_image_format_desc_t *desc = lua_image_format_desc(format);
    return desc ? desc->name : "UNKNOWN";
}

size_t lua_image_format_bytes_per_pixel(lua_image_format_t format)
{
    const lua_image_format_desc_t *desc = lua_image_format_desc(format);
    return desc ? desc->bytes_per_pixel : 0;
}
