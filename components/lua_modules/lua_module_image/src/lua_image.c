/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "claw_lua_module.h"
#include "claw_lua_ipc.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "lua_image_format.h"
#include "lua_image_jpeg.h"
#include "lua_image_png.h"
#include "lua_image_ppa.h"
#include "lua_image_resize.h"
#include "lua_image_transform.h"

#define LUA_MODULE_IMAGE_NAME "image"
#define LUA_IMAGE_FRAME_MT "image.frame"
#define LUA_IMAGE_PIN_MT "image.store_pin"
#define LUA_IMAGE_MAX_FILE_BYTES (4U * 1024U * 1024U)

static const char *TAG = "image";

typedef enum {
    LUA_IMAGE_FILE_FORMAT_UNKNOWN,
    LUA_IMAGE_FILE_FORMAT_JPEG,
    LUA_IMAGE_FILE_FORMAT_PNG,
} lua_image_file_format_t;

typedef struct {
    uint8_t *data;                         ///< Pixel or encoded data owned by this cached buffer entry.
    size_t bytes;                          ///< Buffer size in bytes.
    lua_image_frame_info_t info;           ///< Public metadata reported by frame:info().
    lua_image_frame_release_fn_t release_cb; ///< Optional owner-specific release hook for original producer buffers.
    void *release_ctx;                     ///< Opaque context passed to release_cb.
    bool valid;                            ///< True when this cache slot contains usable data.
    bool owns_data;                        ///< True when the store must release data through release_cb.
} lua_image_buffer_t;

typedef struct {
    int ref_count;                         ///< Number of Lua frame views currently holding this store.
    lua_image_format_t transferred_format;
    lua_image_buffer_t buffers[LUA_IMAGE_FORMAT_COUNT]; ///< Per-format cache entries for one logical image.
    bool closed;                           ///< Set once the store has started final teardown.
} lua_image_store_t;

typedef struct lua_image_frame_t {
    lua_image_store_t *store;              ///< Shared backing store that owns original and converted buffers.
    lua_image_format_t format;             ///< Selected format view exposed by this Lua userdata.
    bool closed;                           ///< True after this view has released its store reference.
} lua_image_frame_ud_t;

static void lua_image_free_owned_frame(void *ctx, const uint8_t *data)
{
    (void)ctx;
    free((void *)data);
}

static lua_image_buffer_t *lua_image_store_get_buffer(lua_image_store_t *store, lua_image_format_t format)
{
    if (store == NULL || format < LUA_IMAGE_FORMAT_RGB565LE || format >= LUA_IMAGE_FORMAT_COUNT) {
        return NULL;
    }
    return &store->buffers[format];
}

static const lua_image_buffer_t *lua_image_frame_get_buffer(const lua_image_frame_ud_t *frame)
{
    lua_image_buffer_t *buffer = NULL;

    if (frame == NULL || frame->closed || frame->store == NULL || frame->store->closed) {
        return NULL;
    }
    buffer = lua_image_store_get_buffer(frame->store, frame->format);
    if (buffer == NULL || !buffer->valid || buffer->data == NULL) {
        return NULL;
    }
    return buffer;
}

static void lua_image_store_release_buffer(lua_image_buffer_t *buffer)
{
    if (buffer == NULL || !buffer->valid) {
        return;
    }
    if (buffer->owns_data && buffer->release_cb != NULL && buffer->data != NULL) {
        buffer->release_cb(buffer->release_ctx, buffer->data);
    }
    memset(buffer, 0, sizeof(*buffer));
}

static void lua_image_store_unref(lua_image_store_t *store)
{
    if (store == NULL) {
        return;
    }
    store->ref_count--;
    if (store->ref_count > 0) {
        return;
    }
    if (store->ref_count < 0) {
        ESP_LOGE(TAG, "image store refcount underflow");
    }
    store->closed = true;
    for (int i = 0; i < LUA_IMAGE_FORMAT_COUNT; i++) {
        lua_image_store_release_buffer(&store->buffers[i]);
    }
    free(store);
}

static void lua_image_store_ref(lua_image_store_t *store)
{
    if (store == NULL) {
        return;
    }
    store->ref_count++;
}

static int lua_image_pin_release(lua_State *L)
{
    lua_image_store_t **pin = luaL_checkudata(L, 1, LUA_IMAGE_PIN_MT);
    lua_image_store_unref(*pin);
    *pin = NULL;
    return 0;
}

/* Pushes a to-be-closed slot that holds a reference to the frame's store until the calling C function
 * returns or raises. Native allocations may run finalizers that release the source frame meanwhile.
 * __gc covers coroutines that die with an error and therefore never close the slot.
 * Returns NULL, with the empty slot pushed, if the frame is already released. */
static lua_image_store_t *lua_image_pin_store(lua_State *L, const lua_image_frame_ud_t *frame)
{
    lua_image_store_t **pin = lua_newuserdata(L, sizeof(*pin));
    *pin = NULL;
    if (luaL_newmetatable(L, LUA_IMAGE_PIN_MT)) {
        lua_pushcfunction(L, lua_image_pin_release);
        lua_setfield(L, -2, "__close");
        lua_pushcfunction(L, lua_image_pin_release);
        lua_setfield(L, -2, "__gc");
    }
    lua_setmetatable(L, -2);
    lua_toclose(L, -1);
    if (frame->closed || frame->store == NULL || frame->store->closed) {
        return NULL;
    }
    *pin = frame->store;
    lua_image_store_ref(*pin);
    return *pin;
}

static bool lua_image_has_suffix_ci(const char *path, const char *suffix)
{
    size_t path_len;
    size_t suffix_len;

    if (path == NULL || suffix == NULL) {
        return false;
    }
    path_len = strlen(path);
    suffix_len = strlen(suffix);
    if (path_len < suffix_len) {
        return false;
    }
    path += path_len - suffix_len;
    for (size_t i = 0; i < suffix_len; i++) {
        if (tolower((unsigned char)path[i]) != tolower((unsigned char)suffix[i])) {
            return false;
        }
    }
    return true;
}

static lua_image_file_format_t lua_image_guess_file_format(const char *path)
{
    if (lua_image_has_suffix_ci(path, ".jpg") || lua_image_has_suffix_ci(path, ".jpeg")) {
        return LUA_IMAGE_FILE_FORMAT_JPEG;
    }
    if (lua_image_has_suffix_ci(path, ".png")) {
        return LUA_IMAGE_FILE_FORMAT_PNG;
    }
    return LUA_IMAGE_FILE_FORMAT_UNKNOWN;
}

static bool lua_image_check_format_value(lua_Integer value, lua_image_format_t *out)
{
    if (value < LUA_IMAGE_FORMAT_RGB565LE || value >= LUA_IMAGE_FORMAT_COUNT) {
        return false;
    }
    *out = (lua_image_format_t)value;
    return true;
}

static void lua_image_set_format_constant(lua_State *L, const char *name, lua_image_format_t format)
{
    lua_pushinteger(L, (lua_Integer)format);
    lua_setfield(L, -2, name);
}

static void lua_image_set_format_constants(lua_State *L)
{
    lua_image_set_format_constant(L, "RGB565", LUA_IMAGE_FORMAT_RGB565LE);
    lua_image_set_format_constant(L, "RGB565_BE", LUA_IMAGE_FORMAT_RGB565BE);
    lua_image_set_format_constant(L, "RGB888", LUA_IMAGE_FORMAT_RGB888);
    lua_image_set_format_constant(L, "BGR888", LUA_IMAGE_FORMAT_BGR888);
    lua_image_set_format_constant(L, "GRAY8", LUA_IMAGE_FORMAT_GRAY8);
    lua_image_set_format_constant(L, "YUYV", LUA_IMAGE_FORMAT_YUYV);
    lua_image_set_format_constant(L, "UYVY", LUA_IMAGE_FORMAT_UYVY);
    lua_image_set_format_constant(L, "JPEG", LUA_IMAGE_FORMAT_JPEG);
    lua_image_set_format_constant(L, "MJPEG", LUA_IMAGE_FORMAT_MJPEG);
}

static lua_image_frame_ud_t *lua_image_check_frame(lua_State *L, int index)
{
    return (lua_image_frame_ud_t *)luaL_checkudata(L, index, LUA_IMAGE_FRAME_MT);
}

static void lua_image_frame_do_release(lua_image_frame_ud_t *frame)
{
    if (frame == NULL || frame->closed) {
        return;
    }
    frame->closed = true;
    if (frame->store != NULL) {
        lua_image_store_unref(frame->store);
        frame->store = NULL;
    }
}

static void lua_image_push_frame_info(lua_State *L, const lua_image_frame_ud_t *frame)
{
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(frame);

    if (buffer == NULL) {
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "bytes");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "width");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "height");
        lua_pushstring(L, "");
        lua_setfield(L, -2, "pixel_format");
        lua_pushinteger(L, 0);
        lua_setfield(L, -2, "timestamp_us");
        lua_pushboolean(L, false);
        lua_setfield(L, -2, "valid");
        return;
    }

    lua_pushinteger(L, (lua_Integer)buffer->bytes);
    lua_setfield(L, -2, "bytes");
    lua_pushinteger(L, buffer->info.width);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, buffer->info.height);
    lua_setfield(L, -2, "height");
    lua_pushstring(L, buffer->info.pixel_format);
    lua_setfield(L, -2, "pixel_format");
    lua_pushinteger(L, (lua_Integer)buffer->info.timestamp_us);
    lua_setfield(L, -2, "timestamp_us");
    lua_pushboolean(L, true);
    lua_setfield(L, -2, "valid");
}

static int lua_image_frame_method_data(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(frame);

    if (buffer == NULL) {
        return luaL_error(L, "image.frame is already released");
    }
    lua_pushlstring(L, (const char *)buffer->data, buffer->bytes);
    return 1;
}

static int lua_image_frame_method_info(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);

    lua_newtable(L);
    lua_image_push_frame_info(L, frame);
    return 1;
}

static int lua_image_frame_method_release(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);
    lua_image_frame_do_release(frame);
    return 0;
}

static int lua_image_frame_gc(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);
    lua_image_frame_do_release(frame);
    return 0;
}

/* Lua 5.4+ to-be-closed hook. */
static int lua_image_frame_close(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);
    lua_image_frame_do_release(frame);
    return 0;
}

static int lua_image_frame_tostring(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(frame);

    lua_pushfstring(L,
                    "image.frame(%s, bytes=%d, %dx%d, format=%s)",
                    buffer == NULL ? "released" : "valid",
                    buffer == NULL ? 0 : (int)buffer->bytes,
                    buffer == NULL ? 0 : buffer->info.width,
                    buffer == NULL ? 0 : buffer->info.height,
                    buffer == NULL ? "" : buffer->info.pixel_format);
    return 1;
}

static const char frame_type;

static void release_transferred_frame(void *store)
{
    lua_image_store_unref(store);
}

static int frame_send(lua_State *L)
{
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 1);
    claw_lua_ipc_handle_t e = claw_lua_ipc_check_sender(L, 2);
    if (!frame->store || frame->closed) {
        return claw_lua_module_error(L, "closed", "frame was released");
    }
    if (frame->store->ref_count != 1) {
        return claw_lua_module_error(L, "shared", "release other views before transfer");
    }
    frame->store->transferred_format = frame->format;
    esp_err_t err = claw_lua_ipc_send_lease(e, (claw_ipc_lease_t) {
        .type = &frame_type, .object = frame->store,
        .release = release_transferred_frame
    });
    if (err != ESP_OK) {
        return claw_lua_module_error(L, err == CLAW_LUA_ERR_BUSY ? "full" :
                                     err == ESP_ERR_INVALID_STATE ? "closed" : "unavailable", esp_err_to_name(err));
    }
    frame->store = NULL;
    frame->closed = true;
    lua_pushboolean(L, true);
    return 1;
}

static void lua_image_create_frame_metatable(lua_State *L)
{
    if (luaL_newmetatable(L, LUA_IMAGE_FRAME_MT) == 0) {
        lua_pop(L, 1);
        return;
    }

    lua_newtable(L);
    lua_pushcfunction(L, lua_image_frame_method_data);
    lua_setfield(L, -2, "data");
    lua_pushcfunction(L, lua_image_frame_method_info);
    lua_setfield(L, -2, "info");
    lua_pushcfunction(L, lua_image_frame_method_release);
    lua_setfield(L, -2, "release");
    lua_pushcfunction(L, frame_send);
    lua_setfield(L, -2, "send");
    lua_setfield(L, -2, "__index");

    lua_pushcfunction(L, lua_image_frame_gc);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, lua_image_frame_close);
    lua_setfield(L, -2, "__close");
    lua_pushcfunction(L, lua_image_frame_tostring);
    lua_setfield(L, -2, "__tostring");
    lua_pop(L, 1);
}

static lua_image_frame_ud_t *lua_image_new_frame(lua_State *L)
{
    lua_image_create_frame_metatable(L);
    lua_image_frame_ud_t *frame = lua_newuserdata(L, sizeof(*frame));
    *frame = (lua_image_frame_ud_t) {
        0
    };
    luaL_getmetatable(L, LUA_IMAGE_FRAME_MT);
    lua_setmetatable(L, -2);
    return frame;
}

lua_image_frame_handle_t lua_image_prepare_frame(lua_State *L)
{
    return lua_image_new_frame(L);
}

static int receive_frame(lua_State *L)
{
    claw_lua_ipc_handle_t e = claw_lua_ipc_self(L);
    if (!claw_lua_ipc_ready(e, CLAW_IPC_INBOX)) {
        return claw_lua_module_error(L, "empty", "inbox is empty");
    }
    lua_image_frame_ud_t *frame = lua_image_new_frame(L);
    claw_ipc_lease_t lease;
    esp_err_t err = claw_lua_ipc_recv_lease(e, &frame_type, &lease);
    if (err != ESP_OK) {
        return claw_lua_module_error(L, err == ESP_ERR_INVALID_RESPONSE ? "wrong_type" : "closed", esp_err_to_name(err));
    }
    frame->store = lease.object;
    frame->format = frame->store->transferred_format;
    return 1;
}

static esp_err_t lua_image_init_frame(lua_image_frame_ud_t *frame, lua_image_format_t format,
                                      const uint8_t *data, size_t bytes, const lua_image_frame_info_t *info,
                                      lua_image_frame_release_fn_t release_cb, void *release_ctx)
{
    lua_image_store_t *store = calloc(1, sizeof(*store));
    if (store == NULL) {
        ESP_LOGE(TAG, "image store alloc failed");
        return ESP_ERR_NO_MEM;
    }
    store->ref_count = 1;
    lua_image_buffer_t *buffer = &store->buffers[format];
    buffer->data = (uint8_t *)data;
    buffer->bytes = bytes;
    buffer->info = *info;
    buffer->info.bytes = bytes;
    buffer->release_cb = release_cb;
    buffer->release_ctx = release_ctx;
    buffer->valid = true;
    buffer->owns_data = true;

    frame->store = store;
    frame->format = format;
    return ESP_OK;
}

esp_err_t lua_image_adopt_frame(lua_image_frame_handle_t frame,
                                const uint8_t *data,
                                size_t bytes,
                                const lua_image_frame_info_t *info,
                                lua_image_frame_release_fn_t release_cb,
                                void *release_ctx)
{
    lua_image_format_t format;
    if (frame == NULL || frame->store || data == NULL || info == NULL || release_cb == NULL) {
        ESP_LOGE(TAG, "invalid image frame push args");
        return ESP_ERR_INVALID_ARG;
    }
    if (!lua_image_format_from_fourcc(info->pixel_format, &format)) {
        ESP_LOGE(TAG, "push frame unsupported pixel format: %s", info->pixel_format[0] ? info->pixel_format : "(empty)");
        return ESP_ERR_NOT_SUPPORTED;
    }

    return lua_image_init_frame(frame, format, data, bytes, info, release_cb, release_ctx);
}

static int lua_image_push_frame_view(lua_State *L, lua_image_store_t *store, lua_image_format_t format)
{
    lua_image_buffer_t *buffer = lua_image_store_get_buffer(store, format);

    if (L == NULL || store == NULL || store->closed || buffer == NULL || !buffer->valid || buffer->data == NULL) {
        ESP_LOGE(TAG, "push frame view invalid: format=%d", (int)format);
        return luaL_error(L, "image frame view unavailable");
    }

    lua_image_frame_ud_t *frame = lua_image_new_frame(L);
    lua_image_store_ref(store);
    frame->store = store;
    frame->format = format;
    return 1;
}

esp_err_t lua_image_borrow_frame(lua_State *L, int index, lua_image_frame_borrow_t *out)
{
    lua_image_frame_ud_t *frame;
    const lua_image_buffer_t *buffer;

    if (L == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));

    frame = (lua_image_frame_ud_t *)luaL_testudata(L, index, LUA_IMAGE_FRAME_MT);
    if (frame == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    buffer = lua_image_frame_get_buffer(frame);
    if (buffer == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    out->data = buffer->data;
    out->bytes = buffer->bytes;
    out->format = frame->format;
    out->info = buffer->info;
    return ESP_OK;
}

static esp_err_t lua_image_source_from_buffer(const lua_image_buffer_t *buffer, lua_image_format_t format, lua_image_source_t *out)
{
    if (buffer == NULL || out == NULL || !buffer->valid || buffer->data == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    out->data = buffer->data;
    out->bytes = buffer->bytes;
    out->width = buffer->info.width;
    out->height = buffer->info.height;
    out->format = format;
    strlcpy(out->source_format, buffer->info.pixel_format, sizeof(out->source_format));
    return ESP_OK;
}

static lua_image_buffer_t *lua_image_store_find_source(lua_image_store_t *store, lua_image_format_t preferred, lua_image_format_t *out_format)
{
    lua_image_buffer_t *buffer = lua_image_store_get_buffer(store, preferred);

    if (buffer != NULL && buffer->valid && buffer->data != NULL) {
        if (out_format) {
            *out_format = preferred;
        }
        return buffer;
    }
    for (int i = 0; i < LUA_IMAGE_FORMAT_COUNT; i++) {
        buffer = &store->buffers[i];
        if (buffer->valid && buffer->data != NULL) {
            if (out_format) {
                *out_format = (lua_image_format_t)i;
            }
            return buffer;
        }
    }
    return NULL;
}

static esp_err_t lua_image_store_commit_view(lua_image_store_t *store, lua_image_format_t format, lua_image_view_t *view, int64_t timestamp_us)
{
    lua_image_buffer_t *buffer = lua_image_store_get_buffer(store, format);
    const char *fourcc = lua_image_format_fourcc(format);

    if (buffer == NULL || view == NULL || view->data == NULL || fourcc == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (buffer->valid) {
        /* A finalizer run by the conversion's allocation filled this format first. */
        lua_image_release_view(view);
        return ESP_OK;
    }

    buffer->data = (uint8_t *)view->data;
    buffer->bytes = view->bytes;
    buffer->info.width = view->width;
    buffer->info.height = view->height;
    buffer->info.bytes = view->bytes;
    buffer->info.timestamp_us = timestamp_us;
    strlcpy(buffer->info.pixel_format, fourcc, sizeof(buffer->info.pixel_format));
    buffer->valid = true;
    buffer->owns_data = view->owned;
    buffer->release_cb = view->owned ? lua_image_free_owned_frame : NULL;
    buffer->release_ctx = NULL;

    /* Ownership or alias lifetime moves into the image store. */
    view->data = NULL;
    view->bytes = 0;
    view->owned = false;
    return ESP_OK;
}

static esp_err_t lua_image_store_convert_from(lua_State *L, lua_image_store_t *store,
                                              lua_image_format_t source_format,
                                              lua_image_format_t target_format,
                                              lua_image_view_t *out)
{
    lua_image_source_t src = {0};
    lua_image_buffer_t *source = lua_image_store_get_buffer(store, source_format);
    esp_err_t err = lua_image_source_from_buffer(source, source_format, &src);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image source unavailable for conversion: %s", lua_image_format_name(source_format));
        return err;
    }
    err = lua_image_convert_view(L, &src, target_format, out);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image store conversion failed: %s -> %s: %s",
                 lua_image_format_name(source_format), lua_image_format_name(target_format), esp_err_to_name(err));
    }
    return err;
}

static esp_err_t lua_image_store_require_format(lua_State *L, lua_image_store_t *store, lua_image_format_t format)
{
    lua_image_buffer_t *target = lua_image_store_get_buffer(store, format);
    lua_image_buffer_t *source = NULL;
    lua_image_format_t source_format = LUA_IMAGE_FORMAT_RGB565LE;
    lua_image_view_t view = {0};
    int64_t timestamp_us = 0;
    esp_err_t err;

    if (store == NULL || store->closed || target == NULL) {
        ESP_LOGE(TAG, "image store unavailable for format: %s", lua_image_format_name(format));
        return ESP_ERR_INVALID_STATE;
    }
    if (target->valid && target->data != NULL) {
        return ESP_OK;
    }

    if (format == LUA_IMAGE_FORMAT_GRAY8 &&
            lua_image_store_get_buffer(store, LUA_IMAGE_FORMAT_RGB565LE)->valid) {
        source_format = LUA_IMAGE_FORMAT_RGB565LE;
        goto convert;
    }
    if (format == LUA_IMAGE_FORMAT_MJPEG && lua_image_store_get_buffer(store, LUA_IMAGE_FORMAT_JPEG)->valid) {
        source_format = LUA_IMAGE_FORMAT_JPEG;
        goto convert;
    }

    source = lua_image_store_find_source(store, LUA_IMAGE_FORMAT_JPEG, &source_format);
    if (source == NULL) {
        ESP_LOGE(TAG, "image store has no source buffer for format: %s", lua_image_format_name(format));
        return ESP_ERR_INVALID_STATE;
    }

convert:
    source = lua_image_store_get_buffer(store, source_format);
    timestamp_us = source != NULL ? source->info.timestamp_us : 0;
    err = lua_image_store_convert_from(L, store, source_format, format, &view);
    if (err != ESP_OK) {
        lua_image_release_view(&view);
        return err;
    }
    err = lua_image_store_commit_view(store, format, &view, timestamp_us);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image store cache commit failed: %s", esp_err_to_name(err));
        lua_image_release_view(&view);
    }
    return err;
}

esp_err_t lua_image_get_view(lua_State *L, int frame_index, lua_image_format_t format, lua_image_view_t *out)
{
    lua_image_frame_ud_t *frame;
    lua_image_buffer_t *buffer;
    esp_err_t err;

    if (L == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    frame = (lua_image_frame_ud_t *)luaL_testudata(L, frame_index, LUA_IMAGE_FRAME_MT);
    if (frame == NULL) {
        ESP_LOGE(TAG, "image.frame expected");
        return ESP_ERR_INVALID_ARG;
    }
    if (frame->closed || frame->store == NULL || frame->store->closed) {
        ESP_LOGE(TAG, "image.frame unavailable for view: %s", lua_image_format_name(format));
        return ESP_ERR_INVALID_STATE;
    }

    /* Finalizers run by the conversion may release the frame; the view borrows its store, so fail then. */
    lua_image_store_t *store = frame->store;
    lua_image_store_ref(store);
    err = lua_image_store_require_format(L, store, format);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image view conversion failed: %s: %s", lua_image_format_name(format), esp_err_to_name(err));
    } else if (frame->closed) {
        ESP_LOGE(TAG, "image.frame released during view conversion: %s", lua_image_format_name(format));
        err = ESP_ERR_INVALID_STATE;
    } else {
        buffer = lua_image_store_get_buffer(store, format);
        out->data = buffer->data;
        out->bytes = buffer->bytes;
        out->width = buffer->info.width;
        out->height = buffer->info.height;
        out->format = format;
        out->owned = false;
        strlcpy(out->source_format, buffer->info.pixel_format, sizeof(out->source_format));
    }
    lua_image_store_unref(store);
    return err;
}

/* image.convert(frame, format)
 * Ensures the requested format exists in the shared store and returns a new frame view. */
static int lua_module_image_convert(lua_State *L)
{
    lua_Integer format_value = luaL_checkinteger(L, 2);
    lua_image_format_t format;
    lua_image_frame_ud_t *source = lua_image_check_frame(L, 1);
    esp_err_t err;

    if (!lua_image_check_format_value(format_value, &format)) {
        return luaL_error(L, "image.convert invalid format constant: %d", (int)format_value);
    }
    lua_image_store_t *store = lua_image_pin_store(L, source);
    if (store == NULL) {
        ESP_LOGE(TAG, "image.convert source frame is released");
        return luaL_error(L, "image frame is released");
    }

    err = lua_image_store_require_format(L, store, format);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "image convert failed: %s: %s", lua_image_format_name(format), esp_err_to_name(err));
        return luaL_error(L, "image.convert failed: %s", esp_err_to_name(err));
    }
    return lua_image_push_frame_view(L, store, format);
}

/* Pick the output format of resize, crop and rotate. Caller may pin it through opts.format;
 * otherwise we mirror the source frame's logical channels (GRAY8 stays
 * gray, everything else lifts to RGB565LE). */
static lua_image_format_t lua_image_check_output_format(lua_State *L, int opts, lua_image_format_t source_format, const char *name)
{
    lua_image_format_t format = source_format == LUA_IMAGE_FORMAT_GRAY8 ? LUA_IMAGE_FORMAT_GRAY8 : LUA_IMAGE_FORMAT_RGB565LE;

    if (opts != 0) {
        lua_getfield(L, opts, "format");
        if (!lua_isnil(L, -1)) {
            lua_Integer value = luaL_checkinteger(L, -1);
            if (!lua_image_check_format_value(value, &format)) {
                luaL_error(L, "%s invalid format constant: %d", name, (int)value);
            }
        }
        lua_pop(L, 1);
    }
    if (format != LUA_IMAGE_FORMAT_RGB565LE && format != LUA_IMAGE_FORMAT_GRAY8) {
        luaL_error(L, "%s output format must be RGB565 or GRAY8, got %s", name, lua_image_format_name(format));
    }
    return format;
}

typedef struct {
    lua_image_rect_t crop;
    int dst_width;
    int dst_height;
    int angle;
    bool flip_x;
    bool flip_y;
    lua_image_resize_filter_t filter;
    lua_image_format_t output_format;
} lua_image_srm_params_t;

static bool lua_image_resize_parse_filter(const char *name, lua_image_resize_filter_t *out)
{
    if (name == NULL || strcmp(name, "nearest") == 0) {
        *out = LUA_IMAGE_RESIZE_FILTER_NEAREST;
        return true;
    }
    if (strcmp(name, "bilinear") == 0) {
        *out = LUA_IMAGE_RESIZE_FILTER_BILINEAR;
        return true;
    }
    return false;
}

static lua_image_resize_filter_t lua_image_check_filter(lua_State *L, int opts, const char *name)
{
    const char *filter_name = NULL;
    lua_image_resize_filter_t filter = LUA_IMAGE_RESIZE_FILTER_NEAREST;

    if (opts == 0) {
        return filter;
    }
    lua_getfield(L, opts, "filter");
    if (!lua_isnil(L, -1)) {
        filter_name = luaL_checkstring(L, -1);
    }
    if (!lua_image_resize_parse_filter(filter_name, &filter)) {
        lua_pop(L, 1);
        luaL_error(L, "%s unsupported filter: %s", name, filter_name);
    }
    lua_pop(L, 1);
    return filter;
}

static int lua_image_opt_int(lua_State *L, int opts, const char *field, int fallback, const char *name)
{
    int isnum = 0;
    lua_getfield(L, opts, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    lua_Integer value = lua_tointegerx(L, -1, &isnum);
    if (!isnum || (lua_Integer)(int)value != value) {
        return luaL_error(L, "%s opts.%s must be an integer", name, field);
    }
    lua_pop(L, 1);
    return (int)value;
}

static bool lua_image_opt_bool(lua_State *L, int opts, const char *field, bool fallback, const char *name)
{
    lua_getfield(L, opts, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return fallback;
    }
    if (!lua_isboolean(L, -1)) {
        lua_pop(L, 1);
        luaL_error(L, "%s opts.%s must be a boolean", name, field);
    }
    bool value = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return value;
}

static int lua_image_normalize_angle(lua_State *L, int opts, const char *field, const char *name)
{
    int isnum = 0;
    lua_getfield(L, opts, field);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    lua_Integer angle = lua_tointegerx(L, -1, &isnum);
    if (!isnum) {
        lua_pop(L, 1);
        return luaL_error(L, "%s opts.%s must be an integer", name, field);
    }
    lua_pop(L, 1);
    if (angle % 90 != 0) {
        return luaL_error(L, "%s angle must be a multiple of 90, got %I", name, (LUAI_UACINT)angle);
    }
    return (int)((angle % 360 + 360) % 360);
}

static void lua_image_parse_rect(lua_State *L, int table_idx, int width, int height, const char *name, lua_image_rect_t *rect)
{
    int abs_idx = lua_absindex(L, table_idx);
    luaL_checktype(L, abs_idx, LUA_TTABLE);
    rect->x = lua_image_opt_int(L, abs_idx, "x", 0, name);
    rect->y = lua_image_opt_int(L, abs_idx, "y", 0, name);
    rect->width = lua_image_opt_int(L, abs_idx, "width", 0, name);
    rect->height = lua_image_opt_int(L, abs_idx, "height", 0, name);
    if (rect->width <= 0 || rect->height <= 0) {
        luaL_error(L, "%s width/height must be positive", name);
    }
    if (rect->x < 0 || rect->y < 0 || rect->x > width - rect->width || rect->y > height - rect->height) {
        luaL_error(L, "%s rectangle %d,%d %dx%d is outside the %dx%d frame", name, rect->x, rect->y, rect->width, rect->height,
                   width, height);
    }
}

/* Shared crop -> scale -> rotate -> mirror pipeline returning a new independent image.frame.
 * The PPA tries reading the original buffer first; on fallback the frame is converted once to
 * output_format, retried on PPA if applicable, or executed in a single CPU pass without intermediate crops. */
static int lua_image_push_srm(lua_State *L, lua_image_store_t *store, lua_image_format_t source_format,
                              const lua_image_srm_params_t *params, const char *name)
{
    if (params->dst_width <= 0 || params->dst_height <= 0 ||
            (size_t)params->dst_width > LUA_IMAGE_MAX_PIXELS / (size_t)params->dst_height) {
        return luaL_error(L, "%s output dimensions %dx%d invalid or exceed pixel limit", name, params->dst_width, params->dst_height);
    }
    bool swap = params->angle == 90 || params->angle == 270;
    int natural_w = swap ? params->crop.height : params->crop.width;
    int natural_h = swap ? params->crop.width : params->crop.height;
    bool scaled = params->dst_width != natural_w || params->dst_height != natural_h;
    bool allow_ppa = !scaled || params->filter == LUA_IMAGE_RESIZE_FILTER_BILINEAR;

    const lua_image_buffer_t *direct = lua_image_store_get_buffer(store, source_format);
    int64_t timestamp_us = direct != NULL ? direct->info.timestamp_us : 0;
    // Reserve the Lua userdata before allocating the native pixel buffer.
    lua_image_frame_ud_t *frame = lua_image_new_frame(L);
    lua_image_source_t src = {0};
    lua_image_view_t output = {0};
    const lua_image_ppa_srm_t ppa_params = {
        .crop = params->crop,
        .dst_width = params->dst_width,
        .dst_height = params->dst_height,
        .angle = params->angle,
        .flip_x = params->flip_x,
        .flip_y = params->flip_y,
        .dst_format = params->output_format,
    };
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
    if (allow_ppa && lua_image_source_from_buffer(direct, source_format, &src) == ESP_OK) {
        err = lua_image_ppa_srm(L, &src, &ppa_params, &output);
        if (err == ESP_ERR_NO_MEM) {
            return luaL_error(L, "%s failed: %s", name, esp_err_to_name(err));
        }
    }
    if (err != ESP_OK) {
        lua_image_view_t transient = {0};
        const lua_image_buffer_t *cached = lua_image_store_get_buffer(store, params->output_format);
        lua_image_view_t canonical_view = {0};

        if (cached != NULL && cached->valid && cached->data != NULL) {
            canonical_view.data = cached->data;
            canonical_view.bytes = cached->bytes;
            canonical_view.width = cached->info.width;
            canonical_view.height = cached->info.height;
            canonical_view.format = params->output_format;
            strlcpy(canonical_view.source_format, cached->info.pixel_format, sizeof(canonical_view.source_format));
            timestamp_us = cached->info.timestamp_us;
        } else {
            lua_image_format_t conv_src_format = source_format;
            const lua_image_buffer_t *conv_src = direct;
            /* Reuse an already cached RGB565LE buffer when deriving GRAY8 transiently. */
            if (params->output_format == LUA_IMAGE_FORMAT_GRAY8) {
                const lua_image_buffer_t *rgb565 = lua_image_store_get_buffer(store, LUA_IMAGE_FORMAT_RGB565LE);
                if (rgb565 != NULL && rgb565->valid && rgb565->data != NULL) {
                    conv_src = rgb565;
                    conv_src_format = LUA_IMAGE_FORMAT_RGB565LE;
                }
            }
            if (conv_src == NULL || !conv_src->valid || conv_src->data == NULL) {
                conv_src = lua_image_store_find_source(store, source_format, &conv_src_format);
            }
            if (conv_src == NULL) {
                return luaL_error(L, "%s converted buffer missing", name);
            }
            timestamp_us = conv_src->info.timestamp_us;
            err = lua_image_store_convert_from(L, store, conv_src_format, params->output_format, &transient);
            if (err != ESP_OK) {
                lua_image_release_view(&transient);
                return luaL_error(L, "%s source conversion failed: %s", name, esp_err_to_name(err));
            }
            canonical_view = transient;
        }

        src.data = canonical_view.data;
        src.bytes = canonical_view.bytes;
        src.width = canonical_view.width;
        src.height = canonical_view.height;
        src.format = params->output_format;
        strlcpy(src.source_format, canonical_view.source_format, sizeof(src.source_format));

        err = ESP_ERR_NOT_SUPPORTED;
        if (allow_ppa && source_format != params->output_format) {
            err = lua_image_ppa_srm(L, &src, &ppa_params, &output);
            if (err == ESP_ERR_NO_MEM) {
                lua_image_release_view(&transient);
                return luaL_error(L, "%s failed: %s", name, esp_err_to_name(err));
            }
        }
        if (err != ESP_OK) {
            canonical_view.owned = false;
            if (!scaled) {
                err = lua_image_transform_view(L, &canonical_view, &params->crop, params->angle, params->flip_x,
                                               params->flip_y, &output);
            } else {
                err = lua_image_resize_rect_view(L, &canonical_view, &params->crop, params->dst_width,
                                                 params->dst_height, params->angle, params->flip_x, params->flip_y,
                                                 params->filter, &output);
            }
        }
        lua_image_release_view(&transient);
        if (err != ESP_OK) {
            return luaL_error(L, "%s failed: %s", name, esp_err_to_name(err));
        }
    }

    const char *fourcc = lua_image_format_fourcc(params->output_format);
    if (fourcc == NULL) {
        lua_image_release_view(&output);
        return luaL_error(L, "%s internal format error", name);
    }
    lua_image_frame_info_t info = {
        .width = output.width, .height = output.height, .bytes = output.bytes, .timestamp_us = timestamp_us,
    };
    strlcpy(info.pixel_format, fourcc, sizeof(info.pixel_format));
    err = lua_image_init_frame(frame, params->output_format, output.data, output.bytes, &info, lua_image_free_owned_frame, NULL);
    if (err != ESP_OK) {
        lua_image_release_view(&output);
        return luaL_error(L, "%s frame creation failed: %s", name, esp_err_to_name(err));
    }
    return 1;
}

/* image.resize(frame, opts)
 * opts = { width, height, [crop = {x, y, width, height}], [format = image.RGB565|image.GRAY8], [filter = "nearest"|"bilinear"] } */
static int lua_module_image_resize(lua_State *L)
{
    lua_image_frame_ud_t *source = lua_image_check_frame(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);

    lua_image_store_t *store = lua_image_pin_store(L, source);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(source);
    if (store == NULL || buffer == NULL) {
        return luaL_error(L, "image.resize source frame is released");
    }

    lua_image_rect_t rect = {.width = buffer->info.width, .height = buffer->info.height};
    lua_getfield(L, 2, "crop");
    if (!lua_isnil(L, -1)) {
        lua_image_parse_rect(L, -1, buffer->info.width, buffer->info.height, "image.resize", &rect);
    }
    lua_pop(L, 1);

    lua_getfield(L, 2, "width");
    int dst_width = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 2, "height");
    int dst_height = (int)luaL_checkinteger(L, -1);
    lua_pop(L, 1);
    if (dst_width <= 0 || dst_height <= 0) {
        return luaL_error(L, "image.resize width/height must be positive");
    }

    const lua_image_srm_params_t params = {
        .crop = rect,
        .dst_width = dst_width,
        .dst_height = dst_height,
        .filter = lua_image_check_filter(L, 2, "image.resize"),
        .output_format = lua_image_check_output_format(L, 2, source->format, "image.resize"),
    };
    return lua_image_push_srm(L, store, source->format, &params, "image.resize");
}

/* image.crop(frame, { [x = 0], [y = 0], width, height, [format = image.RGB565|image.GRAY8] })
 * Returns a new image.frame with the width x height rectangle whose top-left corner is (x, y). */
static int lua_module_image_crop(lua_State *L)
{
    const lua_image_frame_ud_t *source = lua_image_check_frame(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_image_store_t *store = lua_image_pin_store(L, source);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(source);
    if (store == NULL || buffer == NULL) {
        return luaL_error(L, "image.crop source frame is released");
    }

    lua_image_rect_t rect;
    lua_image_parse_rect(L, 2, buffer->info.width, buffer->info.height, "image.crop", &rect);
    const lua_image_srm_params_t params = {
        .crop = rect,
        .dst_width = rect.width,
        .dst_height = rect.height,
        .output_format = lua_image_check_output_format(L, 2, source->format, "image.crop"),
    };
    return lua_image_push_srm(L, store, source->format, &params, "image.crop");
}

/* image.rotate(frame, angle, [{ format = image.RGB565|image.GRAY8 }])
 * Returns a new image.frame rotated clockwise; angle is a multiple of 90 degrees and may be negative. */
static int lua_module_image_rotate(lua_State *L)
{
    const lua_image_frame_ud_t *source = lua_image_check_frame(L, 1);
    lua_Integer angle = luaL_checkinteger(L, 2);
    int opts = lua_isnoneornil(L, 3) ? 0 : 3;
    if (opts != 0) {
        luaL_checktype(L, opts, LUA_TTABLE);
    }
    lua_image_store_t *store = lua_image_pin_store(L, source);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(source);
    if (store == NULL || buffer == NULL) {
        return luaL_error(L, "image.rotate source frame is released");
    }
    if (angle % 90 != 0) {
        return luaL_error(L, "image.rotate angle must be a multiple of 90, got %I", (LUAI_UACINT)angle);
    }

    int norm_angle = (int)((angle % 360 + 360) % 360);
    bool swap = norm_angle == 90 || norm_angle == 270;
    const lua_image_srm_params_t params = {
        .crop = {.width = buffer->info.width, .height = buffer->info.height},
        .dst_width = swap ? buffer->info.height : buffer->info.width,
        .dst_height = swap ? buffer->info.width : buffer->info.height,
        .angle = norm_angle,
        .output_format = lua_image_check_output_format(L, opts, source->format, "image.rotate"),
    };
    return lua_image_push_srm(L, store, source->format, &params, "image.rotate");
}

/* image.flip(frame, "horizontal"|"vertical"|"both", [{ format = image.RGB565|image.GRAY8 }]) */
static int lua_module_image_flip(lua_State *L)
{
    const lua_image_frame_ud_t *source = lua_image_check_frame(L, 1);
    const char *mode = luaL_checkstring(L, 2);
    int opts = lua_isnoneornil(L, 3) ? 0 : 3;
    if (opts != 0) {
        luaL_checktype(L, opts, LUA_TTABLE);
    }
    bool flip_x = strcmp(mode, "horizontal") == 0 || strcmp(mode, "both") == 0;
    bool flip_y = strcmp(mode, "vertical") == 0 || strcmp(mode, "both") == 0;
    if (!flip_x && !flip_y) {
        return luaL_error(L, "image.flip unsupported mode: %s", mode);
    }

    lua_image_store_t *store = lua_image_pin_store(L, source);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(source);
    if (store == NULL || buffer == NULL) {
        return luaL_error(L, "image.flip source frame is released");
    }

    const lua_image_srm_params_t params = {
        .crop = {.width = buffer->info.width, .height = buffer->info.height},
        .dst_width = buffer->info.width,
        .dst_height = buffer->info.height,
        .flip_x = flip_x,
        .flip_y = flip_y,
        .output_format = lua_image_check_output_format(L, opts, source->format, "image.flip"),
    };
    return lua_image_push_srm(L, store, source->format, &params, "image.flip");
}

/* image.transform(frame, { [crop], [width, height], [rotate], [flip_x], [flip_y], [filter], [format] })
 * Order: crop -> scale -> rotate (cw) -> flip_x / flip_y. width/height describe final output size. */
static int lua_module_image_transform(lua_State *L)
{
    const lua_image_frame_ud_t *source = lua_image_check_frame(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);

    lua_image_store_t *store = lua_image_pin_store(L, source);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(source);
    if (store == NULL || buffer == NULL) {
        return luaL_error(L, "image.transform source frame is released");
    }

    lua_image_rect_t crop = {.width = buffer->info.width, .height = buffer->info.height};
    lua_getfield(L, 2, "crop");
    if (!lua_isnil(L, -1)) {
        lua_image_parse_rect(L, -1, buffer->info.width, buffer->info.height, "image.transform", &crop);
    }
    lua_pop(L, 1);

    int angle = lua_image_normalize_angle(L, 2, "rotate", "image.transform");
    bool flip_x = lua_image_opt_bool(L, 2, "flip_x", false, "image.transform");
    bool flip_y = lua_image_opt_bool(L, 2, "flip_y", false, "image.transform");
    bool swap = angle == 90 || angle == 270;

    lua_getfield(L, 2, "width");
    bool has_w = !lua_isnil(L, -1);
    lua_pop(L, 1);
    lua_getfield(L, 2, "height");
    bool has_h = !lua_isnil(L, -1);
    lua_pop(L, 1);
    if (has_w != has_h) {
        return luaL_error(L, "image.transform opts.width and opts.height must be provided together");
    }

    int dst_width = has_w ? lua_image_opt_int(L, 2, "width", 0, "image.transform") : (swap ? crop.height : crop.width);
    int dst_height = has_h ? lua_image_opt_int(L, 2, "height", 0, "image.transform") : (swap ? crop.width : crop.height);
    if (dst_width <= 0 || dst_height <= 0) {
        return luaL_error(L, "image.transform width/height must be positive");
    }

    const lua_image_srm_params_t params = {
        .crop = crop,
        .dst_width = dst_width,
        .dst_height = dst_height,
        .angle = angle,
        .flip_x = flip_x,
        .flip_y = flip_y,
        .filter = lua_image_check_filter(L, 2, "image.transform"),
        .output_format = lua_image_check_output_format(L, 2, source->format, "image.transform"),
    };
    return lua_image_push_srm(L, store, source->format, &params, "image.transform");
}

static int lua_image_load_png(lua_State *L, const char *path, size_t path_length)
{
    if (strlen(path) != path_length || !claw_lua_runtime_path_access(L, path, false, false)) {
        return luaL_error(L, "image.load_file PNG path is not readable: %s", path);
    }

    // Reserve the Lua userdata before allocating the native pixel buffer.
    lua_image_frame_ud_t *frame = lua_image_new_frame(L);
    lua_image_view_t view = {0};
    esp_err_t err = lua_image_png_read(L, path, &view);
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
        return luaL_error(L, "image.load_file PNG decode failed for %s: %s", path, esp_err_to_name(err));
    }

    const lua_image_frame_info_t info = {.width = view.width, .height = view.height, .pixel_format = LUA_IMAGE_FOURCC_RGB888};
    err = lua_image_init_frame(frame, view.format, view.data, view.bytes, &info, lua_image_free_owned_frame, NULL);
    if (err != ESP_OK) {
        lua_image_release_view(&view);
        return luaL_error(L, "image.load_file PNG frame creation failed: %s", esp_err_to_name(err));
    }
    return 1;
}

/* image.load_file(path) loads an owned image.frame. */
static int lua_module_image_load_file(lua_State *L)
{
    size_t path_length;
    const char *path = luaL_checklstring(L, 1, &path_length);
    lua_image_file_format_t format = lua_image_guess_file_format(path);
    FILE *file = NULL;
    long file_size = 0;
    uint8_t *data = NULL;
    jpeg_dec_config_t config = DEFAULT_JPEG_DEC_CONFIG();
    jpeg_dec_handle_t decoder = NULL;
    jpeg_dec_io_t io = {0};
    jpeg_dec_header_info_t header = {0};
    jpeg_error_t jpeg_err;
    lua_image_frame_info_t info = {0};
    esp_err_t err;

    if (format == LUA_IMAGE_FILE_FORMAT_PNG) {
        return lua_image_load_png(L, path, path_length);
    }
    if (format != LUA_IMAGE_FILE_FORMAT_JPEG) {
        return luaL_error(L, "image.load_file unsupported image file suffix: %s", path);
    }
    // Reserve the Lua userdata before opening the file or allocating its buffer.
    lua_image_frame_ud_t *frame = lua_image_new_frame(L);

    file = fopen(path, "rb");
    if (file == NULL) {
        return luaL_error(L, "image.load_file failed to open %s: errno=%d", path, errno);
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return luaL_error(L, "image.load_file seek failed for %s", path);
    }
    file_size = ftell(file);
    if (file_size <= 0 || file_size > INT_MAX || (unsigned long)file_size > LUA_IMAGE_MAX_FILE_BYTES) {
        ESP_LOGE(TAG, "image.load_file invalid file size: %ld bytes (limit=%u)", file_size, (unsigned)LUA_IMAGE_MAX_FILE_BYTES);
        fclose(file);
        return luaL_error(L, "image.load_file invalid file size for %s", path);
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return luaL_error(L, "image.load_file seek failed for %s", path);
    }

    data = lua_image_alloc_pixels(L, (size_t)file_size);
    if (data == NULL) {
        ESP_LOGE(TAG, "image.load_file file buffer alloc failed: %u bytes", (unsigned)file_size);
        fclose(file);
        return luaL_error(L, "image.load_file no memory");
    }
    if (fread(data, 1, (size_t)file_size, file) != (size_t)file_size) {
        free(data);
        fclose(file);
        return luaL_error(L, "image.load_file read failed for %s", path);
    }
    fclose(file);

    config.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_err = jpeg_dec_open(&config, &decoder);
    if (jpeg_err != JPEG_ERR_OK) {
        ESP_LOGE(TAG, "jpeg_dec_open failed while loading file: %d", jpeg_err);
        free(data);
        return luaL_error(L, "image.load_file decoder open failed");
    }
    io.inbuf = data;
    io.inbuf_len = (int)file_size;
    jpeg_err = jpeg_dec_parse_header(decoder, &io, &header);
    jpeg_dec_close(decoder);
    if (jpeg_err != JPEG_ERR_OK || header.width == 0 || header.height == 0) {
        ESP_LOGE(TAG, "image.load_file invalid JPEG header: err=%d size=%ux%u", jpeg_err, (unsigned)header.width, (unsigned)header.height);
        free(data);
        return luaL_error(L, "image.load_file invalid JPEG file: %s", path);
    }
    if ((size_t)header.width > SIZE_MAX / (size_t)header.height ||
            (size_t)header.width * (size_t)header.height > LUA_IMAGE_MAX_PIXELS) {
        ESP_LOGE(TAG, "image.load_file JPEG exceeds pixel limit: %ux%u (limit=%u)",
                 (unsigned)header.width, (unsigned)header.height, (unsigned)LUA_IMAGE_MAX_PIXELS);
        free(data);
        return luaL_error(L, "image.load_file invalid JPEG file: %s", path);
    }

    info.width = (int)header.width;
    info.height = (int)header.height;
    info.bytes = (size_t)file_size;
    info.timestamp_us = 0;
    strlcpy(info.pixel_format, LUA_IMAGE_FOURCC_JPEG, sizeof(info.pixel_format));

    err = lua_image_init_frame(frame, LUA_IMAGE_FORMAT_JPEG, data, (size_t)file_size, &info, lua_image_free_owned_frame, NULL);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "JPEG file frame creation failed: %s", esp_err_to_name(err));
        free(data);
        return luaL_error(L, "image.load_file failed: %s", esp_err_to_name(err));
    }
    return 1;
}

static const char *lua_image_save_error_code(esp_err_t err)
{
    switch (err) {
    case ESP_ERR_NO_MEM:
        return "no_memory";
    case ESP_ERR_INVALID_SIZE:
        return "too_large";
    case ESP_ERR_NOT_FINISHED:
        return "cancelled";
    case ESP_ERR_NOT_SUPPORTED:
        return "not_supported";
    default:
        return "write_failed";
    }
}

/* image.save_file(path, frame) writes the frame in the format implied by the suffix, replacing any existing file. */
static int lua_module_image_save_file(lua_State *L)
{
    size_t path_length;
    const char *path = luaL_checklstring(L, 1, &path_length);
    lua_image_frame_ud_t *frame = lua_image_check_frame(L, 2);
    lua_image_file_format_t format = lua_image_guess_file_format(path);
    if (strlen(path) != path_length || format == LUA_IMAGE_FILE_FORMAT_UNKNOWN) {
        return claw_lua_module_error(L, "invalid_args", "image path must end in .png, .jpg or .jpeg");
    }
    if (!claw_lua_runtime_path_access(L, path, true, false)) {
        return claw_lua_module_error(L, "path_denied", "image path is not writable");
    }
    lua_image_store_t *store = lua_image_pin_store(L, frame);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(frame);
    lua_image_source_t source;
    if (store == NULL || buffer == NULL || lua_image_source_from_buffer(buffer, frame->format, &source) != ESP_OK) {
        return claw_lua_module_error(L, "invalid_state", "image.frame is already released");
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        return claw_lua_module_error(L, "write_failed", strerror(errno));
    }
    size_t bytes = 0;
    esp_err_t err = format == LUA_IMAGE_FILE_FORMAT_PNG ? lua_image_png_write(L, path, &source, &bytes) :
                    lua_image_jpeg_write(L, path, &source, &bytes);
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
        return claw_lua_module_error(L, lua_image_save_error_code(err), esp_err_to_name(err));
    }
    lua_createtable(L, 0, 5);
    lua_pushstring(L, path);
    lua_setfield(L, -2, "path");
    lua_pushstring(L, format == LUA_IMAGE_FILE_FORMAT_PNG ? "image/png" : "image/jpeg");
    lua_setfield(L, -2, "mime_type");
    lua_pushinteger(L, source.width);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, source.height);
    lua_setfield(L, -2, "height");
    lua_pushinteger(L, (lua_Integer)bytes);
    lua_setfield(L, -2, "bytes");
    return 1;
}

int luaopen_image(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"convert", lua_module_image_convert},
        {"resize", lua_module_image_resize},
        {"crop", lua_module_image_crop},
        {"rotate", lua_module_image_rotate},
        {"flip", lua_module_image_flip},
        {"transform", lua_module_image_transform},
        {"load_file", lua_module_image_load_file},
        {"save_file", lua_module_image_save_file},
        {"receive_frame", receive_frame},
        {NULL, NULL},
    };

    lua_image_create_frame_metatable(L);
    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    lua_image_set_format_constants(L);
    return 1;
}

esp_err_t lua_module_image_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, LUA_MODULE_IMAGE_NAME, luaopen_image, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_image_desc, "image", lua_module_image_register);
