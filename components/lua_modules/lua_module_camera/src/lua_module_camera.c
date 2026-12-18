/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_camera.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "claw_lua_module.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lua_image.h"
#include "esp_video_device.h"
#include "lauxlib.h"
#include "lua.h"
#include "camera_hal.h"
#include "claw_lua_hw.h"

#define LUA_MODULE_CAMERA_NAME "camera"

static const char *TAG = "lua_camera";

static const char s_camera_lease_key;

typedef struct {
    atomic_uint refs; // One per VM owner and one per outstanding HAL frame.
    claw_lua_hw_lease_t lease;
} camera_session_t;

static esp_err_t session_release(camera_session_t *session)
{
    if (!session || atomic_fetch_sub(&session->refs, 1) != 1) {
        return ESP_OK;
    }
    esp_err_t err = ESP_OK;
    if (session->lease.id) {
        err = camera_close();
        if (err == ESP_OK) {
            err = claw_lua_hw_release(&session->lease);
        }
    }
    free(session);
    return err;
}

static int lua_camera_gc(lua_State *L)
{
    camera_session_t **slot = lua_touserdata(L, 1);
    esp_err_t err = session_release(*slot);
    *slot = NULL;
    if (err != ESP_OK) {
        ESP_LOGE("lua_camera", "Cleanup failed: %s", esp_err_to_name(err));
    }
    return 0;
}

static camera_session_t **camera_session_slot(lua_State *L, bool create)
{
    lua_rawgetp(L, LUA_REGISTRYINDEX, &s_camera_lease_key);
    camera_session_t **slot = lua_touserdata(L, -1);
    if (!slot && create) {
        lua_pop(L, 1);
        slot = lua_newuserdata(L, sizeof(*slot));
        *slot = NULL;
        if (luaL_newmetatable(L, "camera.lease")) {
            lua_pushcfunction(L, lua_camera_gc);
            lua_setfield(L, -2, "__gc");
        }
        lua_setmetatable(L, -2);
        lua_pushvalue(L, -1);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &s_camera_lease_key);
    }
    lua_pop(L, 1);
    if (create && !*slot) {
        *slot = calloc(1, sizeof(**slot));
        if (!*slot) {
            luaL_error(L, "cannot allocate camera session");
        }
        atomic_init(&(*slot)->refs, 1);
    }
    return slot;
}

static claw_lua_hw_lease_t *lua_camera_lease(lua_State *L, bool create)
{
    camera_session_t **slot = camera_session_slot(L, create);
    return slot && *slot ? &(*slot)->lease : NULL;
}

static void lua_camera_require(lua_State *L)
{
    claw_lua_hw_lease_t *lease = lua_camera_lease(L, false);
    if (!lease || !lease->id) {
        luaL_error(L, "camera is not owned by this Lua environment");
    }
}

static const char *lua_module_camera_source_name(esp_video_device_source_t source)
{
    switch (source) {
    case ESP_VIDEO_DEVICE_SOURCE_MIPI_CSI:
        return "mipi_csi";
    case ESP_VIDEO_DEVICE_SOURCE_DVP:
        return "dvp";
    case ESP_VIDEO_DEVICE_SOURCE_SPI:
        return "spi";
    case ESP_VIDEO_DEVICE_SOURCE_USB_UVC:
        return "usb_uvc";
    default:
        return "unknown";
    }
}

static int lua_module_camera_list_devices(lua_State *L)
{
    size_t count = 0;
    esp_err_t err = esp_video_get_capture_device_count(&count);

    if (err != ESP_OK) {
        return luaL_error(L, "camera device discovery failed: %s", esp_err_to_name(err));
    }

    lua_createtable(L, (int)count, 0);
    for (size_t i = 0; i < count; i++) {
        esp_video_capture_device_info_t info = {0};
        err = esp_video_get_capture_device_info(i, &info);
        if (err != ESP_OK) {
            return luaL_error(L, "camera device discovery changed: %s", esp_err_to_name(err));
        }
        lua_createtable(L, 0, 4);
        lua_pushstring(L, info.path);
        lua_setfield(L, -2, "path");
        lua_pushstring(L, lua_module_camera_source_name(info.source));
        lua_setfield(L, -2, "source");
        lua_pushboolean(L, info.removable);
        lua_setfield(L, -2, "removable");
        lua_pushinteger(L, (lua_Integer)info.capabilities);
        lua_setfield(L, -2, "capabilities");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

/* The frame can be returned on a different task after its producer has exited. */
static void lua_module_camera_frame_release_cb(void *ctx, const uint8_t *data)
{
    if (data != NULL) {
        esp_err_t err = camera_release_frame((void *)data);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "failed to release camera frame: %s", esp_err_to_name(err));
        }
    }
    esp_err_t err = session_release(ctx);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "failed to close camera session: %s", esp_err_to_name(err));
    }
}

/* Pack a 4-char FOURCC string into the V4L2 uint32 code. Rejects anything that
 * is not exactly four printable bytes. */
static int lua_module_camera_parse_fourcc(lua_State *L, const char *fourcc, uint32_t *out)
{
    size_t len = (fourcc != NULL) ? strlen(fourcc) : 0;
    if (len != 4) {
        return luaL_error(L, "pixel format must be a 4-char FOURCC string (got %d chars)", (int)len);
    }
    *out = ((uint32_t)(uint8_t)fourcc[0])
           | ((uint32_t)(uint8_t)fourcc[1] << 8)
           | ((uint32_t)(uint8_t)fourcc[2] << 16)
           | ((uint32_t)(uint8_t)fourcc[3] << 24);
    return 0;
}

static int lua_module_camera_optional_uint_field(lua_State *L, int table_idx, const char *name, uint32_t *out)
{
    lua_getfield(L, table_idx, name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    if (!lua_isinteger(L, -1)) {
        lua_pop(L, 1);
        return luaL_error(L, "opts.%s must be an integer", name);
    }
    lua_Integer value = lua_tointeger(L, -1);
    lua_pop(L, 1);
    if (value < 0 || value > UINT32_MAX) {
        return luaL_error(L, "opts.%s out of range", name);
    }
    *out = (uint32_t)value;
    return 0;
}

static int lua_module_camera_optional_bool_field(lua_State *L, int table_idx, const char *name, bool *out)
{
    lua_getfield(L, table_idx, name);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        return 0;
    }
    if (!lua_isboolean(L, -1)) {
        lua_pop(L, 1);
        return luaL_error(L, "opts.%s must be a boolean", name);
    }
    *out = lua_toboolean(L, -1) != 0;
    lua_pop(L, 1);
    return 0;
}

static esp_err_t lua_module_camera_resolve_fourcc(const uint32_t *preferred, int n_preferred,
                                                  uint32_t *out_fourcc)
{
    for (int p = 0; p < n_preferred; p++) {
        for (uint32_t i = 0; ; i++) {
            camera_format_desc_t desc = {0};
            esp_err_t err = camera_enum_format(i, &desc);
            if (err == ESP_ERR_NOT_FOUND) {
                break;
            }
            if (err != ESP_OK) {
                return err;
            }
            if (desc.pixel_format == preferred[p]) {
                *out_fourcc = desc.pixel_format;
                return ESP_OK;
            }
        }
    }
    return ESP_ERR_NOT_FOUND;
}

/* Walk VIDIOC_ENUM_FRAMESIZES for @p fourcc and return the first discrete
 * size. ESP_ERR_NOT_FOUND when the driver does not enumerate discrete sizes
 * for this format (only stepwise/continuous, or no entries at all). */
static esp_err_t lua_module_camera_enum_first_discrete_size(uint32_t fourcc,
                                                            uint32_t *out_width, uint32_t *out_height)
{
    for (uint32_t j = 0; ; j++) {
        camera_frame_size_t fsz = {0};
        esp_err_t err = camera_enum_frame_size(fourcc, j, &fsz);
        if (err == ESP_ERR_NOT_FOUND) {
            break;
        }
        if (err != ESP_OK) {
            return err;
        }
        if (fsz.type == CAMERA_FRAME_SIZE_DISCRETE) {
            *out_width = fsz.width;
            *out_height = fsz.height;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_FOUND;
}

static int lua_module_camera_describe_available(char *out, size_t out_size)
{
    camera_format_desc_t desc = {0};
    size_t written = 0;

    out[0] = '\0';
    for (uint32_t i = 0; ; i++) {
        esp_err_t err = camera_enum_format(i, &desc);
        if (err != ESP_OK) {
            break;
        }
        int n = snprintf(out + written, out_size - written, "%s%s",
                         written == 0 ? "" : ",", desc.pixel_format_str);
        if (n < 0 || (size_t)n >= out_size - written) {
            break;
        }
        written += (size_t)n;
    }
    return (int)written;
}

static int lua_module_camera_open(lua_State *L)
{
    const char *dev_path;
    camera_open_opts_t opts = {0};
    bool opt_nearest = false;
    enum { LUA_CAMERA_MAX_PREFERRED = 16 };
    uint32_t preferred[LUA_CAMERA_MAX_PREFERRED];
    int n_preferred = 0;
    bool has_format = false;
    bool has_opts_table = false;
    esp_err_t err;

    dev_path = luaL_checkstring(L, 1);

    if (!lua_isnoneornil(L, 2)) {
        if (!lua_istable(L, 2)) {
            return luaL_error(L, "camera.open opts must be a table");
        }
        has_opts_table = true;

        lua_getfield(L, 2, "format");
        if (!lua_isnil(L, -1)) {
            if (!lua_istable(L, -1)) {
                lua_pop(L, 1);
                return luaL_error(L,
                                  "camera.open opts.format must be an array of FOURCC strings, e.g. { \"RGBP\" }");
            }
            lua_Integer raw_count = luaL_len(L, -1);
            if (raw_count <= 0) {
                lua_pop(L, 1);
                return luaL_error(L, "camera.open opts.format must be a non-empty array");
            }
            if (raw_count > LUA_CAMERA_MAX_PREFERRED) {
                lua_pop(L, 1);
                return luaL_error(L, "camera.open opts.format length %d exceeds limit %d",
                                  (int)raw_count, LUA_CAMERA_MAX_PREFERRED);
            }
            for (lua_Integer i = 1; i <= raw_count; i++) {
                lua_rawgeti(L, -1, i);
                if (!lua_isstring(L, -1)) {
                    lua_pop(L, 2);
                    return luaL_error(L, "camera.open opts.format[%d] must be a FOURCC string", (int)i);
                }
                const char *fourcc = lua_tostring(L, -1);
                lua_module_camera_parse_fourcc(L, fourcc, &preferred[n_preferred++]);
                lua_pop(L, 1);
            }
            has_format = true;
        }
        lua_pop(L, 1); /* format value (array or nil) */

        lua_module_camera_optional_uint_field(L, 2, "width", &opts.width);
        lua_module_camera_optional_uint_field(L, 2, "height", &opts.height);
        lua_module_camera_optional_bool_field(L, 2, "nearest", &opt_nearest);
    }

    claw_lua_hw_lease_t *lease = lua_camera_lease(L, true);
    if (!lease->id) {
        char key[CLAW_HW_KEY_SIZE];
        const char *keys[] = { claw_hw_key_device(key, sizeof(key), "camera") };
        err = claw_lua_hw_claim(L, lease, "lua/camera", keys, 1);
        if (err != ESP_OK) {
            return luaL_error(L, "camera claim failed: %s", esp_err_to_name(err));
        }
    }

    /* Fast path: nothing to enumerate. Pass through to the HAL — either no
     * opts at all (idempotent open) or exact (w, h) with no nearest snap. */
    bool needs_probe = has_format || (opt_nearest && opts.width != 0 && opts.height != 0);
    if (!needs_probe) {
        err = camera_open(dev_path, has_opts_table ? &opts : NULL);
        if (err == ESP_ERR_INVALID_STATE) {
            return luaL_error(L, "camera open with opts requires close first (already open)");
        }
        if (err != ESP_OK) {
            return luaL_error(L, "camera open failed: %s", esp_err_to_name(err));
        }
        lua_pushboolean(L, 1);
        return 1;
    }

    /* Probe-open so we can enumerate. The probe path silently closes any
     * existing session — callers that hit this path explicitly asked for a
     * non-default configuration, and refusing here would require them to
     * also call camera.close() before every reconfigure. */
    if (camera_is_open()) {
        err = camera_close();
        if (err != ESP_OK) {
            return luaL_error(L, "camera open: close-before-probe failed: %s", esp_err_to_name(err));
        }
    }
    err = camera_open(dev_path, NULL);
    if (err != ESP_OK) {
        return luaL_error(L, "camera open: probe failed: %s", esp_err_to_name(err));
    }

    /* Resolve fourcc. */
    uint32_t chosen_fourcc = 0;
    if (has_format) {
        err = lua_module_camera_resolve_fourcc(preferred, n_preferred, &chosen_fourcc);
        if (err == ESP_ERR_NOT_FOUND) {
            char avail[64];
            lua_module_camera_describe_available(avail, sizeof(avail));
            (void)camera_close();
            return luaL_error(L, "camera open: none of requested formats supported; sensor offers {%s}", avail);
        }
        if (err != ESP_OK) {
            (void)camera_close();
            return luaL_error(L, "camera open: format enumerate failed: %s", esp_err_to_name(err));
        }
    } else {
        camera_stream_info_t info = {0};
        err = camera_get_stream_info(&info);
        if (err != ESP_OK) {
            (void)camera_close();
            return luaL_error(L, "camera open: read probe stream info failed: %s", esp_err_to_name(err));
        }
        chosen_fourcc = info.pixel_format;
    }

    /* Resolve (width, height) under the chosen fourcc.
     *   - user gave size + nearest=true → snap via camera_find_closest_size
     *   - user gave size + nearest=false → verbatim (HAL S_FMT will fail loudly
     *     if the driver rejects the request — that is the documented contract)
     *   - user gave no size + format was specified → first enumerated discrete
     *     for the chosen fourcc so we don't carry over a default size that
     *     belonged to a different pixel format
     *   - if enumeration is unavailable on this driver, keep what we have
     *     (zero) and let the HAL fall back to its G_FMT defaults */
    uint32_t final_w = opts.width;
    uint32_t final_h = opts.height;
    if (final_w != 0 && final_h != 0 && opt_nearest) {
        uint32_t exact_w = 0;
        uint32_t exact_h = 0;
        esp_err_t cerr = camera_find_closest_size(chosen_fourcc, final_w, final_h, &exact_w, &exact_h);
        if (cerr == ESP_OK) {
            final_w = exact_w;
            final_h = exact_h;
        }
    } else if (final_w == 0 && final_h == 0 && has_format) {
        uint32_t enum_w = 0;
        uint32_t enum_h = 0;
        if (lua_module_camera_enum_first_discrete_size(chosen_fourcc, &enum_w, &enum_h) == ESP_OK) {
            final_w = enum_w;
            final_h = enum_h;
        }
    }

    /* If the probe already landed on the target configuration, skip the
     * close/reopen cycle. */
    camera_stream_info_t current = {0};
    if (camera_get_stream_info(&current) == ESP_OK
            && current.pixel_format == chosen_fourcc
            && (final_w == 0 || current.width == final_w)
            && (final_h == 0 || current.height == final_h)) {
        lua_pushboolean(L, 1);
        return 1;
    }

    camera_open_opts_t reopen = {
        .pixel_format = chosen_fourcc,
        .width = final_w,
        .height = final_h,
    };
    err = camera_close();
    if (err != ESP_OK) {
        return luaL_error(L, "camera open: close-before-reopen failed: %s", esp_err_to_name(err));
    }
    err = camera_open(dev_path, &reopen);
    if (err != ESP_OK) {
        return luaL_error(L, "camera open: reopen failed: %s", esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_camera_set_vflip(lua_State *L)
{
    lua_camera_require(L);
    luaL_checktype(L, 1, LUA_TBOOLEAN);
    const bool enable = lua_toboolean(L, 1) != 0;
    esp_err_t err = camera_set_vflip(enable);

    if (err == ESP_ERR_INVALID_STATE) {
        return luaL_error(L, "camera set_vflip failed: camera not opened");
    }
    if (err != ESP_OK) {
        return luaL_error(L, "camera set_vflip failed: %s", esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_camera_set_hmirror(lua_State *L)
{
    lua_camera_require(L);
    luaL_checktype(L, 1, LUA_TBOOLEAN);
    const bool enable = lua_toboolean(L, 1) != 0;
    esp_err_t err = camera_set_hmirror(enable);

    if (err == ESP_ERR_INVALID_STATE) {
        return luaL_error(L, "camera set_hmirror failed: camera not opened");
    }
    if (err != ESP_OK) {
        return luaL_error(L, "camera set_hmirror failed: %s", esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

/* camera.is_open() -> bool */
static int lua_module_camera_is_open(lua_State *L)
{
    claw_lua_hw_lease_t *lease = lua_camera_lease(L, false);
    lua_pushboolean(L, lease && lease->id && camera_is_open());
    return 1;
}

/* camera.is_streaming() -> bool */
static int lua_module_camera_is_streaming(lua_State *L)
{
    claw_lua_hw_lease_t *lease = lua_camera_lease(L, false);
    lua_pushboolean(L, lease && lease->id && camera_is_streaming());
    return 1;
}

static int lua_module_camera_flush(lua_State *L)
{
    lua_camera_require(L);
    esp_err_t err = camera_flush();

    if (err == ESP_ERR_INVALID_STATE) {
        return luaL_error(L, "camera flush failed: not streaming or one or more frames are still borrowed");
    }
    if (err != ESP_OK) {
        return luaL_error(L, "camera flush failed: %s", esp_err_to_name(err));
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_module_camera_push_fps_for_size(lua_State *L, uint32_t pixel_format,
                                               uint32_t w, uint32_t h)
{
    camera_frame_interval_t interval = {0};
    int count = 0;

    lua_newtable(L); /* fps array */
    for (uint32_t k = 0; ; k++) {
        esp_err_t err = camera_enum_frame_interval(pixel_format, w, h, k, &interval);
        if (err != ESP_OK) {
            break;
        }
        if (interval.type != CAMERA_FRAME_SIZE_DISCRETE) {
            break;
        }
        if (interval.numerator == 0) {
            continue;
        }
        if (interval.denominator % interval.numerator == 0) {
            lua_pushinteger(L, (lua_Integer)(interval.denominator / interval.numerator));
        } else {
            lua_pushnumber(L, (lua_Number)interval.denominator / (lua_Number)interval.numerator);
        }
        lua_rawseti(L, -2, ++count);
    }
    return count;
}

static int lua_module_camera_list_formats(lua_State *L)
{
    lua_camera_require(L);
    camera_format_desc_t desc = {0};

    lua_newtable(L);

    for (uint32_t i = 0; ; i++) {
        esp_err_t err = camera_enum_format(i, &desc);
        if (err == ESP_ERR_NOT_FOUND) {
            break;
        }
        if (err == ESP_ERR_INVALID_STATE) {
            return luaL_error(L, "camera list_formats failed: camera not opened");
        }
        if (err != ESP_OK) {
            return luaL_error(L, "camera list_formats failed: %s", esp_err_to_name(err));
        }

        lua_newtable(L); /* format entry */
        lua_pushstring(L, desc.pixel_format_str);
        lua_setfield(L, -2, "format");
        lua_pushstring(L, desc.description);
        lua_setfield(L, -2, "description");

        lua_newtable(L); /* sizes (array of discrete) */
        int discrete_count = 0;

        for (uint32_t j = 0; ; j++) {
            camera_frame_size_t fsz = {0};
            esp_err_t serr = camera_enum_frame_size(desc.pixel_format, j, &fsz);
            if (serr == ESP_ERR_NOT_FOUND) {
                break;
            }
            if (serr != ESP_OK) {
                return luaL_error(L, "camera enum_frame_size failed: %s", esp_err_to_name(serr));
            }

            if (fsz.type != CAMERA_FRAME_SIZE_DISCRETE) {
                /* Keep the Lua shape simple: list_formats exposes only discrete sizes. */
                break;
            }

            lua_newtable(L); /* size entry */
            lua_pushinteger(L, (lua_Integer)fsz.width);
            lua_setfield(L, -2, "w");
            lua_pushinteger(L, (lua_Integer)fsz.height);
            lua_setfield(L, -2, "h");
            /* Only attach fps when the driver enumerates discrete intervals. */
            int fps_count = lua_module_camera_push_fps_for_size(L, desc.pixel_format,
                                                                fsz.width, fsz.height);
            if (fps_count > 0) {
                lua_setfield(L, -2, "fps");
            } else {
                lua_pop(L, 1);
            }

            lua_rawseti(L, -2, ++discrete_count);
        }

        lua_setfield(L, -2, "sizes");

        lua_rawseti(L, -2, (lua_Integer)(i + 1));
    }

    return 1;
}

static int lua_module_camera_info(lua_State *L)
{
    lua_camera_require(L);
    camera_stream_info_t info = {0};
    esp_err_t err = camera_get_stream_info(&info);

    if (err == ESP_ERR_INVALID_STATE) {
        return luaL_error(L, "camera info failed: camera not opened, call camera.open() first");
    }
    if (err != ESP_OK) {
        return luaL_error(L, "camera info failed: %s", esp_err_to_name(err));
    }

    lua_newtable(L);
    lua_pushinteger(L, info.width);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, info.height);
    lua_setfield(L, -2, "height");
    lua_pushstring(L, info.pixel_format_str);
    lua_setfield(L, -2, "pixel_format");
    uint32_t borrowed;
    if (camera_get_borrowed_count(&borrowed) == ESP_OK) {
        lua_pushinteger(L, borrowed);
        lua_setfield(L, -2, "borrowed_frames");
    }
    return 1;
}

static bool camera_capture_stopped(void *ctx)
{
    return claw_lua_runtime_stop_requested(ctx);
}

static int lua_module_camera_get_frame(lua_State *L)
{
    lua_camera_require(L);
    camera_frame_info_t frame_info = {0};
    lua_image_frame_info_t info = {0};
    int timeout_ms = (int)luaL_optinteger(L, 1, 0);
    uint8_t *frame_data = NULL;
    size_t frame_bytes = 0;
    esp_err_t err;

    if (timeout_ms < 0) {
        return luaL_error(L, "timeout_ms must be non-negative");
    }

    camera_session_t *session = *camera_session_slot(L, false);
    lua_image_frame_handle_t frame = lua_image_prepare_frame(L);
    claw_lua_runtime_check_interrupt(L);
    timeout_ms = (int)claw_lua_runtime_remaining_ms(L, timeout_ms ? (uint32_t)timeout_ms : CAMERA_DEFAULT_TIMEOUT_MS);
    err = camera_capture_frame(timeout_ms, camera_capture_stopped, L, &frame_data, &frame_bytes, &frame_info);
    if (err != ESP_OK) {
        claw_lua_runtime_check_interrupt(L);
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return luaL_error(L, "camera get_frame failed: camera not opened or no capture buffer is available");
    }
    if (err != ESP_OK) {
        return luaL_error(L, "camera get_frame failed: %s", esp_err_to_name(err));
    }

    info.width = (int)frame_info.width;
    info.height = (int)frame_info.height;
    info.bytes = frame_bytes;
    info.timestamp_us = frame_info.timestamp_us;
    strlcpy(info.pixel_format, frame_info.pixel_format_str, sizeof(info.pixel_format));

    err = lua_image_adopt_frame(frame, frame_data, frame_bytes, &info, lua_module_camera_frame_release_cb, session);
    if (err != ESP_OK) {
        /* push failed before transferring ownership; we still hold the buffer */
        camera_release_frame(frame_data);
        return luaL_error(L, "camera get_frame failed: %s", esp_err_to_name(err));
    }
    atomic_fetch_add(&session->refs, 1);
    return 1;
}

#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
// The same HAL and format as get_frame(), without a VM crossing for each frame.
static int camera_benchmark_capture(lua_State *L)
{
    lua_camera_require(L);
    lua_Integer seconds = luaL_checkinteger(L, 1);
    luaL_argcheck(L, seconds >= 1 && seconds <= 600, 1, "expected 1..600 seconds");
    int64_t start = esp_timer_get_time(), end = start + (int64_t)seconds * 1000000;
    unsigned frames = 0;
    while (esp_timer_get_time() < end) {
        if (claw_lua_runtime_stop_requested(L)) {
            claw_lua_runtime_check_interrupt(L);
            return 0;
        }
        uint8_t *data;
        size_t bytes;
        camera_frame_info_t info;
        esp_err_t err = camera_capture_frame((int)claw_lua_runtime_remaining_ms(L, 1000), camera_capture_stopped, L, &data, &bytes, &info);
        if (err == ESP_OK) {
            err = camera_release_frame(data);
        }
        if (err != ESP_OK) {
            claw_lua_runtime_check_interrupt(L);
            return luaL_error(L, "capture/return failed: %s", esp_err_to_name(err));
        }
        frames++;
    }
    lua_pushnumber(L, (lua_Number)frames * 1000000 / (esp_timer_get_time() - start));
    return 1;
}
#endif

static int lua_module_camera_close(lua_State *L)
{
    camera_session_t **slot = camera_session_slot(L, false);
    esp_err_t err = slot ? session_release(*slot) : ESP_OK;
    if (slot) {
        *slot = NULL;
    }

    if (err != ESP_OK) {
        return luaL_error(L, "camera close failed: %s", esp_err_to_name(err));
    }

    lua_pushboolean(L, 1);
    return 1;
}

int luaopen_camera(lua_State *L)
{
    static const luaL_Reg funcs[] = {
#if CONFIG_CLAW_THREAD_IPC_BENCHMARK
        {"benchmark_capture", camera_benchmark_capture},
#endif
        {"list_devices", lua_module_camera_list_devices},
        {"open",         lua_module_camera_open},
        {"info",         lua_module_camera_info},
        {"get_frame",    lua_module_camera_get_frame},
        {"flush",        lua_module_camera_flush},
        {"set_vflip",    lua_module_camera_set_vflip},
        {"set_hmirror",  lua_module_camera_set_hmirror},
        {"is_open",      lua_module_camera_is_open},
        {"is_streaming", lua_module_camera_is_streaming},
        {"list_formats", lua_module_camera_list_formats},
        {"close",        lua_module_camera_close},
        {NULL, NULL},
    };

    lua_newtable(L);
    luaL_setfuncs(L, funcs, 0);
    return 1;
}

esp_err_t lua_module_camera_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, LUA_MODULE_CAMERA_NAME, luaopen_camera, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_camera_desc, "camera", lua_module_camera_register);
