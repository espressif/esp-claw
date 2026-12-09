/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Test fixture shared by the image test app and the on-device JPEG relay.
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "frame_probe.h"
#include "lua_image.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#if !CONFIG_IDF_TARGET_LINUX
#include "esp_heap_caps.h"
#endif

#define FRAME_PATTERN_MAX_SIDE 1280
#define FRAME_HEAP_BLOCK_MT "frame_probe.heap_block"

static const uint8_t pixels[] = {17, 23};
static atomic_uint returns, bad_returns;
static _Atomic(const uint8_t *) remembered[2];
static atomic_size_t remembered_size[2];
static void return_frame(void *ctx, const uint8_t *data)
{
    if (ctx != &returns || data != pixels) {
        atomic_fetch_add(&bad_returns, 1);
    }
    atomic_fetch_add(&returns, 1);
}

static int frame_new(lua_State *L)
{
    const lua_image_frame_info_t info = {.width = 2, .height = 1, .bytes = sizeof(pixels), .pixel_format = "GREY"};
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    if (lua_image_adopt_frame(frame, pixels, sizeof(pixels), &info, return_frame, &returns) != ESP_OK) {
        return luaL_error(L, "cannot create test frame");
    }
    return 1;
}

static int frame_check(lua_State *L)
{
    lua_image_frame_borrow_t view;
    if (lua_image_borrow_frame(L, 1, &view) != ESP_OK || view.data != pixels || view.bytes != sizeof(pixels)) {
        return luaL_error(L, "test frame changed backing storage");
    }
    return 0;
}

static int frame_returns(lua_State *L)
{
    if (atomic_load(&bad_returns)) {
        return luaL_error(L, "invalid frame return callback");
    }
    lua_pushinteger(L, atomic_load(&returns));
    return 1;
}

// The producer registers two live frames before either VM starts sending.
// Store addresses for equality checks only. The fixture never dereferences them.
static int frame_remember(lua_State *L)
{
    lua_Integer slot = luaL_checkinteger(L, 2);
    luaL_argcheck(L, slot == 1 || slot == 2, 2, "expected slot 1 or 2");
    lua_image_frame_borrow_t view;
    if (lua_image_borrow_frame(L, 1, &view) != ESP_OK) {
        return luaL_error(L, "expected a live image frame");
    }
    if (slot == 2 && view.data == atomic_load(&remembered[0])) {
        return luaL_error(L, "test needs two distinct buffers");
    }
    atomic_store(&remembered_size[slot - 1], view.bytes);
    atomic_store(&remembered[slot - 1], view.data);
    return 0;
}

static int frame_identify(lua_State *L)
{
    lua_image_frame_borrow_t view;
    if (lua_image_borrow_frame(L, 1, &view) != ESP_OK) {
        return luaL_error(L, "expected a live image frame");
    }
    for (size_t i = 0; i < 2; ++i) {
        if (view.data == atomic_load(&remembered[i]) && view.bytes == atomic_load(&remembered_size[i])) {
            lua_pushinteger(L, (lua_Integer)i + 1);
            return 1;
        }
    }
    return luaL_error(L, "JPEG buffer address or byte length changed");
}

static void free_pattern(void *ctx, const uint8_t *data)
{
    (void)ctx;
    free((void *)data);
}

// pattern(width, height, fourcc) creates an owned GREY, RGBP, YUYV, or UYVY frame whose byte i is (i * 7 + 3) % 256.
static int frame_pattern(lua_State *L)
{
    lua_Integer width = luaL_checkinteger(L, 1), height = luaL_checkinteger(L, 2);
    const char *fourcc = luaL_optstring(L, 3, "GREY");
    bool is_yuyv = strcmp(fourcc, "YUYV") == 0;
    bool is_uyvy = strcmp(fourcc, "UYVY") == 0;
    bool is_rgbp = strcmp(fourcc, "RGBP") == 0;
    bool is_grey = strcmp(fourcc, "GREY") == 0;
    luaL_argcheck(L, is_grey || is_rgbp || is_yuyv || is_uyvy, 3, "expected GREY, RGBP, YUYV, or UYVY");
    luaL_argcheck(L, !(is_yuyv || is_uyvy) || (width % 2) == 0, 1, "YUYV/UYVY pattern requires even width");
    size_t bpp = (is_rgbp || is_yuyv || is_uyvy) ? 2 : 1;
    luaL_argcheck(L, width > 0 && width <= FRAME_PATTERN_MAX_SIDE && height > 0 && height <= FRAME_PATTERN_MAX_SIDE, 1, "expected 1..1280 pixels");
    size_t bytes = (size_t)width * (size_t)height * bpp;
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
#if !CONFIG_IDF_TARGET_LINUX
    /* Allocate 64-byte aligned PSRAM frames so large 720p tests match camera/PPA buffers. */
    uint8_t *data = heap_caps_aligned_alloc(64, bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (data == NULL) {
        data = malloc(bytes);
    }
#else
    uint8_t *data = malloc(bytes);
#endif
    if (data == NULL) {
        return luaL_error(L, "cannot allocate pattern");
    }
    for (size_t i = 0; i < bytes; i++) {
        data[i] = (uint8_t)(i * 7 + 3);
    }
    lua_image_frame_info_t info = {.width = (int)width, .height = (int)height, .bytes = bytes};
    strlcpy(info.pixel_format, fourcc, sizeof(info.pixel_format));
    if (lua_image_adopt_frame(frame, data, bytes, &info, free_pattern, NULL) != ESP_OK) {
        free(data);
        data = NULL;
        return luaL_error(L, "cannot create pattern frame");
    }
    return 1;
}

typedef struct {
    uint8_t *ptr;
} frame_heap_block_t;

static int frame_heap_block_release(lua_State *L)
{
    frame_heap_block_t *blk = luaL_checkudata(L, 1, FRAME_HEAP_BLOCK_MT);
    if (blk->ptr != NULL) {
        free(blk->ptr);
        blk->ptr = NULL;
    }
    return 0;
}

static int frame_heap_stats(lua_State *L)
{
    size_t free_bytes = 0;
    size_t min_free_bytes = 0;
    size_t largest_bytes = 0;
    size_t reserve_bytes = 0;
    bool has_psram = false;

#if !CONFIG_IDF_TARGET_LINUX
#ifdef CONFIG_CLAW_LUA_NATIVE_RESERVE_BYTES
    reserve_bytes = CONFIG_CLAW_LUA_NATIVE_RESERVE_BYTES;
#endif
    uint32_t caps = MALLOC_CAP_8BIT;
    if (heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0) {
        caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
        has_psram = true;
    }
    free_bytes = heap_caps_get_free_size(caps);
    min_free_bytes = heap_caps_get_minimum_free_size(caps);
    largest_bytes = heap_caps_get_largest_free_block(caps);
#endif

    lua_createtable(L, 0, 5);
    lua_pushinteger(L, (lua_Integer)free_bytes);
    lua_setfield(L, -2, "free");
    lua_pushinteger(L, (lua_Integer)min_free_bytes);
    lua_setfield(L, -2, "min_free");
    lua_pushinteger(L, (lua_Integer)largest_bytes);
    lua_setfield(L, -2, "largest");
    lua_pushinteger(L, (lua_Integer)reserve_bytes);
    lua_setfield(L, -2, "reserve");
    lua_pushboolean(L, has_psram);
    lua_setfield(L, -2, "psram");
    return 1;
}

static int frame_reserve_heap(lua_State *L)
{
    lua_Integer bytes = luaL_checkinteger(L, 1);
    luaL_argcheck(L, bytes > 0, 1, "bytes must be positive");
    if (luaL_newmetatable(L, FRAME_HEAP_BLOCK_MT)) {
        lua_pushvalue(L, -1);
        lua_setfield(L, -2, "__index");
        lua_pushcfunction(L, frame_heap_block_release);
        lua_setfield(L, -2, "release");
        lua_pushcfunction(L, frame_heap_block_release);
        lua_setfield(L, -2, "__close");
        lua_pushcfunction(L, frame_heap_block_release);
        lua_setfield(L, -2, "__gc");
    }
    frame_heap_block_t *blk = lua_newuserdata(L, sizeof(*blk));
    blk->ptr = NULL;
    lua_pushvalue(L, -2);
    lua_setmetatable(L, -2);
    lua_remove(L, -2);

#if !CONFIG_IDF_TARGET_LINUX
    uint32_t caps = heap_caps_get_total_size(MALLOC_CAP_SPIRAM) > 0 ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) : MALLOC_CAP_8BIT;
    blk->ptr = heap_caps_malloc((size_t)bytes, caps);
#else
    blk->ptr = malloc((size_t)bytes);
#endif
    if (blk->ptr == NULL) {
        lua_pop(L, 1);
        lua_pushnil(L);
    }
    return 1;
}

int frame_probe_open(lua_State *L)
{
    static const luaL_Reg api[] = {{"new", frame_new}, {"check", frame_check}, {"returns", frame_returns},
        {"remember", frame_remember}, {"identify", frame_identify}, {"pattern", frame_pattern},
        {"heap_stats", frame_heap_stats}, {"reserve_heap", frame_reserve_heap}, {NULL, NULL}
    };
    luaL_newlib(L, api);
    return 1;
}
