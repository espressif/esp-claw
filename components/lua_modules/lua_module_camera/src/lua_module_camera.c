/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <limits.h>
#include <math.h>
#include <string.h>

#include "camera_internal.h"
#include "claw_lua_hw.h"
#include "claw_lua_module.h"
#include "claw_lua_wait.h"
#include "esp_log.h"
#include "esp_video_device.h"
#include "lauxlib.h"
#include "lua.h"
#include "lua_image.h"
#include "lua_module_camera.h"

#define LUA_MODULE_CAMERA_NAME "camera"
#define LUA_CAMERA_STREAM_MT   "camera.stream"

static const char *TAG = "lua_camera";

typedef struct {
    claw_lua_hw_handle_t base;
    camera_stream_t *stream;
} lua_camera_ud_t;

static int push_err_pair(lua_State *L, const camera_err_t *err)
{
    lua_pushnil(L);
    lua_createtable(L, 0, 2);
    lua_pushstring(L, camera_err_code_str(err->code));
    lua_setfield(L, -2, "code");
    lua_pushstring(L, err->message[0] != '\0' ? err->message : camera_err_code_str(err->code));
    lua_setfield(L, -2, "message");
    return 2;
}

static const char *source_name(esp_video_device_source_t source)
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

static void parse_fourcc(lua_State *L, const char *str, uint32_t *out)
{
    size_t len = str != NULL ? strlen(str) : 0;
    if (len != 4) {
        luaL_error(L, "pixel format must be a 4-char FOURCC string (got %d chars)", (int)len);
    }
    *out = ((uint32_t)(uint8_t)str[0])
           | ((uint32_t)(uint8_t)str[1] << 8)
           | ((uint32_t)(uint8_t)str[2] << 16)
           | ((uint32_t)(uint8_t)str[3] << 24);
}

static void push_controls_table(lua_State *L, const camera_ctrl_desc_t *ctrls, uint32_t count)
{
    lua_createtable(L, 0, (int)count);
    for (uint32_t i = 0; i < count; ++i) {
        const camera_ctrl_desc_t *c = &ctrls[i];
        lua_createtable(L, 0, 5);
        lua_pushstring(L, c->is_bool ? "bool" : "int");
        lua_setfield(L, -2, "type");
        if (c->is_bool) {
            lua_pushboolean(L, c->default_val != 0);
            lua_setfield(L, -2, "default");
        } else {
            lua_pushinteger(L, (lua_Integer)c->min);
            lua_setfield(L, -2, "min");
            lua_pushinteger(L, (lua_Integer)c->max);
            lua_setfield(L, -2, "max");
            lua_pushinteger(L, (lua_Integer)c->step);
            lua_setfield(L, -2, "step");
            lua_pushinteger(L, (lua_Integer)c->default_val);
            lua_setfield(L, -2, "default");
        }
        lua_setfield(L, -2, c->name);
    }
}

static void parse_opts_common(lua_State *L, int idx, bool is_reconfigure, camera_open_cfg_t *cfg)
{
    static const char *const s_open_keys[] = {
        "width", "height", "format", "nearest", "fps", "buffers", "policy", "settle", "controls", "start", NULL,
    };
    static const char *const s_reconf_keys[] = {
        "width", "height", "format", "nearest", "fps", "buffers", "policy", "settle", "controls", NULL,
    };
    static const char *const s_policy_names[] = {"latest", "fifo", NULL};

    claw_lua_hw_check_table_keys(L, idx, is_reconfigure ? s_reconf_keys : s_open_keys,
                                 is_reconfigure ? "camera.reconfigure" : "camera.open");

    cfg->width = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "width", cfg->width, 0, 65535);
    cfg->height = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "height", cfg->height, 0, 65535);
    if ((cfg->width == 0) != (cfg->height == 0)) {
        luaL_error(L, "opts.width and opts.height must both be specified or both omitted");
    }
    cfg->nearest = claw_lua_hw_opt_bool_field(L, idx, "nearest", cfg->nearest);
    cfg->fps = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "fps", cfg->fps, 0, 240);
    cfg->buffers = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "buffers", cfg->buffers, 1, CAMERA_MAX_BUFFERS);
    cfg->policy = (camera_policy_t)claw_lua_hw_opt_enum_field(L, idx, "policy", s_policy_names, (int)cfg->policy);
    cfg->settle = (uint32_t)claw_lua_hw_opt_int_field(L, idx, "settle", cfg->settle, 0, CAMERA_SETTLE_MAX);
    if (!is_reconfigure) {
        cfg->start = claw_lua_hw_opt_bool_field(L, idx, "start", true);
    }

    lua_getfield(L, idx, "format");
    if (!lua_isnil(L, -1)) {
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            luaL_error(L, "opts.format must be an array of 4-char FOURCC strings");
        }
        lua_Integer len = luaL_len(L, -1);
        if (len <= 0 || len > CAMERA_MAX_PREFERRED_FORMATS) {
            lua_pop(L, 1);
            luaL_error(L, "opts.format must contain 1..%d entries", (int)CAMERA_MAX_PREFERRED_FORMATS);
        }
        cfg->preferred_format_count = 0;
        for (lua_Integer i = 1; i <= len; ++i) {
            lua_rawgeti(L, -1, i);
            if (lua_type(L, -1) != LUA_TSTRING) {
                lua_pop(L, 2);
                luaL_error(L, "opts.format[%d] must be a FOURCC string", (int)i);
            }
            parse_fourcc(L, lua_tostring(L, -1), &cfg->preferred_formats[cfg->preferred_format_count++]);
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);

    lua_getfield(L, idx, "controls");
    if (!lua_isnil(L, -1)) {
        if (!lua_istable(L, -1)) {
            lua_pop(L, 1);
            luaL_error(L, "opts.controls must be a table");
        }
        cfg->control_count = 0;
        lua_pushnil(L);
        while (lua_next(L, -2) != 0) {
            if (lua_type(L, -2) != LUA_TSTRING) {
                lua_pop(L, 3);
                luaL_error(L, "opts.controls keys must be strings");
            }
            const char *name = lua_tostring(L, -2);
            if (camera_v4l2_find_ctrl_by_name(name) == NULL) {
                lua_pop(L, 1);
                luaL_error(L, "unknown camera control '%s'", name);
            }
            if (cfg->control_count >= CAMERA_MAX_CONTROLS) {
                lua_pop(L, 3);
                luaL_error(L, "too many opts.controls entries (max %d)", (int)CAMERA_MAX_CONTROLS);
            }
            camera_ctrl_init_t *c = &cfg->controls[cfg->control_count++];
            strlcpy(c->name, name, sizeof(c->name));
            if (lua_type(L, -1) == LUA_TBOOLEAN) {
                c->is_bool = true;
                c->value = lua_toboolean(L, -1) ? 1 : 0;
            } else if (lua_isinteger(L, -1)) {
                c->is_bool = false;
                c->value = (int64_t)lua_tointeger(L, -1);
            } else {
                lua_pop(L, 3);
                luaL_error(L, "opts.controls.%s must be a boolean or integer", name);
            }
            lua_pop(L, 1);
        }
    }
    lua_pop(L, 1);
}

static esp_err_t lua_camera_ud_destroy(void *raw)
{
    lua_camera_ud_t *ud = raw;
    if (ud == NULL) {
        return ESP_OK;
    }
    ud->base.closing = true;
    claw_lua_guard_detach(&ud->base.guard);
    camera_stream_t *stream = ud->stream;
    ud->stream = NULL;
    if (stream != NULL) {
        camera_stream_detach(stream);
        camera_stream_unref(stream);
    }
    return ESP_OK;
}

static lua_camera_ud_t *check_stream_ud(lua_State *L, int idx)
{
    return (lua_camera_ud_t *)claw_lua_hw_check_handle(L, idx, LUA_CAMERA_STREAM_MT);
}

static void frame_release_cb(void *ctx, const uint8_t *data)
{
    camera_stream_release_frame((camera_stream_t *)ctx, data);
}

static int adopt_acquired_frame(lua_State *L, lua_image_frame_handle_t handle, const camera_frame_t *cf, camera_err_t *err)
{
    lua_image_frame_info_t info = {
        .width = (int)cf->width,
        .height = (int)cf->height,
        .bytes = cf->bytes,
        .timestamp_us = cf->timestamp_us,
    };
    strlcpy(info.pixel_format, cf->format, sizeof(info.pixel_format));

    esp_err_t adopt_err = lua_image_adopt_frame(handle, cf->data, cf->bytes, &info, frame_release_cb, cf->stream);
    if (adopt_err != ESP_OK) {
        camera_stream_release_frame(cf->stream, cf->data);
        lua_pop(L, 1);
        camera_err_set(err, adopt_err == ESP_ERR_NO_MEM ? CAM_ERR_NO_MEM : CAM_ERR_DRIVER,
                       "adopt frame failed: %s", esp_err_to_name(adopt_err));
        return push_err_pair(L, err);
    }
    return 1;
}

static int lua_camera_list_devices(lua_State *L)
{
    size_t count = 0;
    esp_err_t err = esp_video_get_capture_device_count(&count);
    if (err != ESP_OK) {
        return luaL_error(L, "camera device discovery failed: %s", esp_err_to_name(err));
    }

    lua_createtable(L, (int)count, 0);
    for (size_t i = 0; i < count; ++i) {
        esp_video_capture_device_info_t info = {0};
        err = esp_video_get_capture_device_info(i, &info);
        if (err != ESP_OK) {
            return luaL_error(L, "camera device discovery changed: %s", esp_err_to_name(err));
        }
        lua_createtable(L, 0, 4);
        lua_pushstring(L, info.path);
        lua_setfield(L, -2, "path");
        lua_pushstring(L, source_name(info.source));
        lua_setfield(L, -2, "source");
        lua_pushboolean(L, info.removable);
        lua_setfield(L, -2, "removable");
        lua_pushinteger(L, (lua_Integer)info.capabilities);
        lua_setfield(L, -2, "capabilities");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static int lua_camera_probe(lua_State *L)
{
    const char *dev_path = luaL_checkstring(L, 1);
    camera_probe_result_t *res = NULL;
    camera_err_t err = {0};

    if (!camera_probe_device(dev_path, &res, &err)) {
        return push_err_pair(L, &err);
    }

    lua_createtable(L, 0, 2);

    lua_createtable(L, (int)res->format_count, 0);
    for (uint32_t i = 0; i < res->format_count; ++i) {
        const camera_probe_format_t *pf = &res->formats[i];
        lua_createtable(L, 0, pf->has_range ? 6 : 5);
        lua_pushstring(L, pf->format);
        lua_setfield(L, -2, "format");
        lua_pushstring(L, pf->description);
        lua_setfield(L, -2, "description");
        lua_pushboolean(L, pf->compressed);
        lua_setfield(L, -2, "compressed");
        lua_pushboolean(L, pf->emulated);
        lua_setfield(L, -2, "emulated");

        lua_createtable(L, (int)pf->size_count, 0);
        for (uint32_t j = 0; j < pf->size_count; ++j) {
            const camera_probe_size_t *sz = &pf->sizes[j];
            lua_createtable(L, 0, sz->fps_count > 0 ? 3 : 2);
            lua_pushinteger(L, (lua_Integer)sz->width);
            lua_setfield(L, -2, "w");
            lua_pushinteger(L, (lua_Integer)sz->height);
            lua_setfield(L, -2, "h");
            if (sz->fps_count > 0) {
                lua_createtable(L, (int)sz->fps_count, 0);
                for (uint32_t k = 0; k < sz->fps_count; ++k) {
                    double r = floor(sz->fps[k] + 0.5);
                    if (fabs(sz->fps[k] - r) < 1e-6) {
                        lua_pushinteger(L, (lua_Integer)r);
                    } else {
                        lua_pushnumber(L, (lua_Number)sz->fps[k]);
                    }
                    lua_rawseti(L, -2, (lua_Integer)k + 1);
                }
                lua_setfield(L, -2, "fps");
            }
            lua_rawseti(L, -2, (lua_Integer)j + 1);
        }
        lua_setfield(L, -2, "sizes");

        if (pf->has_range) {
            lua_createtable(L, 0, 6);
            lua_pushinteger(L, (lua_Integer)pf->min_width);
            lua_setfield(L, -2, "min_w");
            lua_pushinteger(L, (lua_Integer)pf->max_width);
            lua_setfield(L, -2, "max_w");
            lua_pushinteger(L, (lua_Integer)pf->step_width);
            lua_setfield(L, -2, "step_w");
            lua_pushinteger(L, (lua_Integer)pf->min_height);
            lua_setfield(L, -2, "min_h");
            lua_pushinteger(L, (lua_Integer)pf->max_height);
            lua_setfield(L, -2, "max_h");
            lua_pushinteger(L, (lua_Integer)pf->step_height);
            lua_setfield(L, -2, "step_h");
            lua_setfield(L, -2, "size_range");
        }

        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_setfield(L, -2, "formats");

    push_controls_table(L, res->controls, res->control_count);
    lua_setfield(L, -2, "controls");

    camera_probe_free(res);
    return 1;
}

static bool lookup_device_removable(const char *dev_path)
{
    size_t count = 0;
    if (esp_video_get_capture_device_count(&count) != ESP_OK) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        esp_video_capture_device_info_t info = {0};
        if (esp_video_get_capture_device_info(i, &info) == ESP_OK && strcmp(info.path, dev_path) == 0) {
            return info.removable;
        }
    }
    return false;
}

static int lua_camera_open(lua_State *L)
{
    const char *dev_path = luaL_checkstring(L, 1);
    camera_open_cfg_t cfg = {
        .buffers = CAMERA_DEFAULT_BUFFERS,
        .policy = CAMERA_POLICY_LATEST,
        .settle = 0,
        .start = true,
    };

    if (!lua_isnoneornil(L, 2)) {
        luaL_checktype(L, 2, LUA_TTABLE);
        parse_opts_common(L, 2, false, &cfg);
    }

    bool removable = lookup_device_removable(dev_path);
    lua_camera_ud_t *ud = (lua_camera_ud_t *)lua_newuserdatauv(L, sizeof(*ud), 0);
    memset(ud, 0, sizeof(*ud));
    claw_lua_hw_handle_init(L, &ud->base, LUA_CAMERA_STREAM_MT, lua_camera_ud_destroy);

    camera_err_t err = {0};
    if (!camera_stream_open(L, dev_path, removable, &cfg, &ud->stream, &err)) {
        ud->base.closing = true;
        lua_pop(L, 1);
        return push_err_pair(L, &err);
    }

    claw_lua_hw_handle_attach(L, &ud->base);
    return 1;
}

static int lua_camera_stream_read(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    lua_Integer timeout_arg = luaL_optinteger(L, 2, CAMERA_DEFAULT_TIMEOUT_MS);
    if (timeout_arg < 0 || timeout_arg > INT32_MAX) {
        return luaL_error(L, "timeout_ms must be in [0, %d]", INT32_MAX);
    }
    uint32_t timeout_ms = (uint32_t)timeout_arg;

    lua_image_frame_handle_t handle = lua_image_prepare_frame(L);
    claw_lua_runtime_check_interrupt(L);

    camera_frame_t cf = {0};
    camera_err_t err = {0};
    if (camera_stream_try_acquire_frame(ud->stream, &cf, &err)) {
        return adopt_acquired_frame(L, handle, &cf, &err);
    }
    if (err.code != CAM_ERR_OK) {
        lua_pop(L, 1);
        return push_err_pair(L, &err);
    }
    if (timeout_ms == 0) {
        lua_pop(L, 1);
        camera_stream_record_timeout(ud->stream);
        camera_err_set(&err, CAM_ERR_TIMEOUT, "no camera frame ready");
        return push_err_pair(L, &err);
    }

    claw_lua_wait_source_t src;
    camera_stream_wait_source(ud->stream, &src);
    claw_lua_wait_result_t wres = claw_lua_wait_one_try(L, &src, timeout_ms);
    if (wres == CLAW_LUA_WAIT_STOPPED) {
        lua_pop(L, 1);
        claw_lua_runtime_check_interrupt(L);
        return 0;
    }
    if (wres == CLAW_LUA_WAIT_TIMEOUT) {
        lua_pop(L, 1);
        camera_stream_record_timeout(ud->stream);
        camera_err_set(&err, CAM_ERR_TIMEOUT, "camera read timed out after %u ms", (unsigned)timeout_ms);
        return push_err_pair(L, &err);
    }

    if (camera_stream_try_acquire_frame(ud->stream, &cf, &err)) {
        return adopt_acquired_frame(L, handle, &cf, &err);
    }
    lua_pop(L, 1);
    if (err.code == CAM_ERR_OK) {
        camera_stream_record_timeout(ud->stream);
        camera_err_set(&err, CAM_ERR_TIMEOUT, "no camera frame available");
    }
    return push_err_pair(L, &err);
}

static int lua_camera_stream_try_read(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    lua_image_frame_handle_t handle = lua_image_prepare_frame(L);

    camera_frame_t cf = {0};
    camera_err_t err = {0};
    if (camera_stream_try_acquire_frame(ud->stream, &cf, &err)) {
        return adopt_acquired_frame(L, handle, &cf, &err);
    }
    lua_pop(L, 1);
    if (err.code != CAM_ERR_OK) {
        return push_err_pair(L, &err);
    }
    lua_pushnil(L);
    return 1;
}

static int lua_camera_stream_start(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    camera_err_t err = {0};
    if (!camera_stream_start(ud->stream, &err)) {
        return push_err_pair(L, &err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_camera_stream_stop(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    camera_err_t err = {0};
    if (!camera_stream_stop(ud->stream, &err)) {
        return push_err_pair(L, &err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_camera_stream_reconfigure(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);

    camera_open_cfg_t cfg = {0};
    camera_stream_init_reconf_cfg(ud->stream, &cfg);
    parse_opts_common(L, 2, true, &cfg);

    camera_err_t err = {0};
    if (!camera_stream_reconfigure(ud->stream, &cfg, &err)) {
        return push_err_pair(L, &err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_camera_stream_get_control(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    if (camera_v4l2_find_ctrl_by_name(name) == NULL) {
        return luaL_error(L, "unknown camera control '%s'", name);
    }

    bool is_bool = false;
    int64_t val = 0;
    camera_err_t err = {0};
    if (!camera_stream_get_control(ud->stream, name, &is_bool, &val, &err)) {
        return push_err_pair(L, &err);
    }
    if (is_bool) {
        lua_pushboolean(L, val != 0);
    } else {
        lua_pushinteger(L, (lua_Integer)val);
    }
    return 1;
}

static int lua_camera_stream_set_control(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    const char *name = luaL_checkstring(L, 2);
    if (camera_v4l2_find_ctrl_by_name(name) == NULL) {
        return luaL_error(L, "unknown camera control '%s'", name);
    }

    bool has_bool = false;
    bool bool_val = false;
    int64_t int_val = 0;
    if (lua_type(L, 3) == LUA_TBOOLEAN) {
        has_bool = true;
        bool_val = lua_toboolean(L, 3) != 0;
    } else if (lua_isinteger(L, 3)) {
        int_val = (int64_t)lua_tointeger(L, 3);
    } else {
        return luaL_error(L, "control '%s' value must be a boolean or integer", name);
    }

    camera_err_t err = {0};
    if (!camera_stream_set_control(ud->stream, name, has_bool, bool_val, int_val, &err)) {
        return push_err_pair(L, &err);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int lua_camera_stream_list_controls(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    camera_ctrl_desc_t ctrls[CAMERA_MAX_CONTROLS];
    uint32_t count = 0;
    camera_stream_get_controls(ud->stream, ctrls, CAMERA_MAX_CONTROLS, &count);
    push_controls_table(L, ctrls, count);
    return 1;
}

static int lua_camera_stream_info(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    camera_stream_info_t info;
    camera_stream_get_info(ud->stream, &info);

    lua_createtable(L, 0, 9);
    lua_pushstring(L, info.path);
    lua_setfield(L, -2, "path");
    lua_pushinteger(L, (lua_Integer)info.width);
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, (lua_Integer)info.height);
    lua_setfield(L, -2, "height");
    lua_pushstring(L, info.format);
    lua_setfield(L, -2, "format");
    lua_pushinteger(L, (lua_Integer)info.fps);
    lua_setfield(L, -2, "fps");
    lua_pushinteger(L, (lua_Integer)info.buffers);
    lua_setfield(L, -2, "buffers");
    lua_pushstring(L, camera_policy_str(info.policy));
    lua_setfield(L, -2, "policy");
    lua_pushstring(L, camera_state_str(info.state));
    lua_setfield(L, -2, "state");
    lua_pushinteger(L, (lua_Integer)info.borrowed_frames);
    lua_setfield(L, -2, "borrowed_frames");
    return 1;
}

static int lua_camera_stream_stats(lua_State *L)
{
    lua_camera_ud_t *ud = check_stream_ud(L, 1);
    camera_stream_stats_t stats;
    camera_stream_get_stats(ud->stream, &stats);

    lua_createtable(L, 0, 4);
    lua_pushinteger(L, (lua_Integer)stats.captured);
    lua_setfield(L, -2, "captured");
    lua_pushinteger(L, (lua_Integer)stats.dropped);
    lua_setfield(L, -2, "dropped");
    lua_pushinteger(L, (lua_Integer)stats.errors);
    lua_setfield(L, -2, "errors");
    lua_pushinteger(L, (lua_Integer)stats.timeouts);
    lua_setfield(L, -2, "timeouts");
    return 1;
}

static bool stream_wait_get_source(lua_State *L, int index, claw_lua_wait_source_t *out)
{
    lua_camera_ud_t *ud = (lua_camera_ud_t *)luaL_testudata(L, index, LUA_CAMERA_STREAM_MT);
    if (ud == NULL || ud->base.closing || ud->stream == NULL) {
        return false;
    }
    camera_stream_wait_source(ud->stream, out);
    return true;
}

static const claw_lua_wait_adapter_t s_stream_wait_adapter = {
    .get_source = stream_wait_get_source,
};

int luaopen_camera(lua_State *L)
{
    static const luaL_Reg s_stream_methods[] = {
        {"read",        lua_camera_stream_read},
        {"try_read",    lua_camera_stream_try_read},
        {"start",       lua_camera_stream_start},
        {"stop",        lua_camera_stream_stop},
        {"reconfigure", lua_camera_stream_reconfigure},
        {"get_control", lua_camera_stream_get_control},
        {"set_control", lua_camera_stream_set_control},
        {"list_controls", lua_camera_stream_list_controls},
        {"info",        lua_camera_stream_info},
        {"stats",       lua_camera_stream_stats},
        {NULL, NULL},
    };
    static const luaL_Reg s_lib[] = {
        {"list_devices", lua_camera_list_devices},
        {"probe",        lua_camera_probe},
        {"open",         lua_camera_open},
        {NULL, NULL},
    };

    claw_lua_hw_register_handle_mt(L, LUA_CAMERA_STREAM_MT, s_stream_methods, &s_stream_wait_adapter);
    luaL_newlib(L, s_lib);
    ESP_LOGD(TAG, "Lua camera module loaded");
    return 1;
}

esp_err_t lua_module_camera_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, LUA_MODULE_CAMERA_NAME, luaopen_camera, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_camera_desc, "camera", lua_module_camera_register);
