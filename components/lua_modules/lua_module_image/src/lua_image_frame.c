/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image_frame.h"

#include <stdlib.h>
#include <string.h>

#include "claw_lua_ipc.h"
#include "esp_log.h"
#include "lauxlib.h"

#define LUA_IMAGE_FRAME_MT "image.frame"
#define LUA_IMAGE_PIN_MT "image.store_pin"

static const char *TAG = "image";

typedef struct {
    uint8_t *data;                         ///< Pixel or encoded data owned by this cached buffer entry.
    size_t bytes;                          ///< Buffer size in bytes.
    lua_image_frame_info_t info;           ///< Public metadata reported by frame:info().
    lua_image_frame_release_fn_t release_cb; ///< Optional owner-specific release hook for original producer buffers.
    void *release_ctx;                     ///< Opaque context passed to release_cb.
    bool valid;                            ///< True when this cache slot contains usable data.
    bool owns_data;                        ///< True when the store must release data through release_cb.
} lua_image_buffer_t;

typedef struct lua_image_store {
    lua_image_format_t original_format;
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
    store = NULL;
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

    /* Camera and IPC frames can be consumed without requiring the image module. */
    lua_image_processing_init(L);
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

    lua_pushcfunction(L, lua_image_frame_method_release);
    lua_setfield(L, -2, "__gc");
    lua_pushcfunction(L, lua_image_frame_method_release);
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

int lua_image_receive_frame(lua_State *L)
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
    store->original_format = format;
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

esp_err_t lua_image_adopt_view(lua_image_frame_handle_t frame, lua_image_view_t *view, int64_t timestamp_us)
{
    const char *fourcc = lua_image_format_fourcc(view->format);
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (frame && fourcc && view->data && view->owned) {
        lua_image_frame_info_t info = {.width = view->width, .height = view->height, .timestamp_us = timestamp_us};
        strlcpy(info.pixel_format, fourcc, sizeof(info.pixel_format));
        err = lua_image_init_frame(frame, view->format, view->data, view->bytes, &info, lua_image_free_owned_frame, NULL);
        if (err == ESP_OK) {
            view->owned = false;
        }
    }
    lua_image_release_view(view);
    return err;
}

bool lua_image_pin_input(lua_State *L, int index, lua_image_input_t *input)
{
    const lua_image_frame_ud_t *frame = lua_image_check_frame(L, index);
    input->store = lua_image_pin_store(L, frame);
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(frame);
    if (!input->store || lua_image_source_from_buffer(buffer, frame->format, &input->pixels) != ESP_OK) {
        return false;
    }
    input->timestamp_us = buffer->info.timestamp_us;
    return true;
}

// A slot represents a conversion of the original pixels only. Converting a derived
// view must read that view, never a sibling (or the higher-precision original).
static esp_err_t convert_input(lua_State *L, const lua_image_input_t *input, lua_image_format_t format,
                               lua_image_view_t *out, bool *shared)
{
    lua_image_store_t *store = input->store;
    lua_image_buffer_t *target = lua_image_store_get_buffer(store, format);
    if (!target) {
        return ESP_ERR_INVALID_ARG;
    }
    *shared = input->pixels.format == store->original_format || input->pixels.format == format;
    if (!*shared) {
        return lua_image_convert_view(L, &input->pixels, format, out);
    }
    if (!target->valid) {
        esp_err_t err = lua_image_convert_view(L, &input->pixels, format, out);
        if (err == ESP_OK) {
            err = lua_image_store_commit_view(store, format, out, input->timestamp_us);
        }
        if (err != ESP_OK) {
            return err;
        }
    }
    *out = (lua_image_view_t) {
        .data = target->data, .bytes = target->bytes, .width = target->info.width,
        .height = target->info.height, .format = format,
    };
    strlcpy(out->source_format, target->info.pixel_format, sizeof(out->source_format));
    return ESP_OK;
}

int lua_image_convert_frame(lua_State *L, const lua_image_input_t *input, lua_image_format_t format)
{
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    lua_image_view_t view = {0};
    bool shared = false;
    esp_err_t err = convert_input(L, input, format, &view, &shared);
    if (err == ESP_OK && shared) {
        lua_image_store_ref(input->store);
        frame->store = input->store;
        frame->format = format;
        return 1;
    }
    if (err == ESP_OK && !view.owned) {
        // A JPEG/MJPEG alias of a derived view cannot outlive its source store.
        uint8_t *copy = lua_image_alloc_pixels(L, view.bytes);
        if (!copy) {
            err = ESP_ERR_NO_MEM;
        } else {
            memcpy(copy, view.data, view.bytes);
            view.data = copy;
            view.owned = true;
        }
    }
    if (err == ESP_OK) {
        err = lua_image_adopt_view(frame, &view, input->timestamp_us);
    } else {
        lua_image_release_view(&view);
    }
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
        return luaL_error(L, "image.convert failed: %s", esp_err_to_name(err));
    }
    return 1;
}

esp_err_t lua_image_get_view(lua_State *L, int frame_index, lua_image_format_t format, lua_image_view_t *out)
{
    if (!L || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (lua_image_view_t) {
        0
    };
    lua_image_frame_ud_t *frame = luaL_testudata(L, frame_index, LUA_IMAGE_FRAME_MT);
    if (!frame) {
        return ESP_ERR_INVALID_ARG;
    }
    const lua_image_buffer_t *buffer = lua_image_frame_get_buffer(frame);
    lua_image_input_t input = {.store = frame->store};
    if (lua_image_source_from_buffer(buffer, frame->format, &input.pixels) != ESP_OK) {
        return ESP_ERR_INVALID_STATE;
    }
    input.timestamp_us = buffer->info.timestamp_us;
    // Finalizers may release the frame while allocating the converted pixels.
    lua_image_store_ref(input.store);
    bool shared;
    esp_err_t err = convert_input(L, &input, format, out, &shared);
    if (err == ESP_OK && frame->closed) {
        err = ESP_ERR_INVALID_STATE;
    }
    if (err != ESP_OK) {
        lua_image_release_view(out);
    }
    lua_image_store_unref(input.store);
    return err;
}
