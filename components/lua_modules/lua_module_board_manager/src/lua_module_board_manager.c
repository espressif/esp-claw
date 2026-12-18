/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_module_board_manager.h"

#include <stdbool.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "lauxlib.h"
#include "sdkconfig.h"
#if !CONFIG_IDF_TARGET_LINUX
#include "esp_board_manager_includes.h"
#endif
#include "claw_lua_module.h"

#if CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_ORIENTATION_CONFIGURED || \
    CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ORIENTATION_CONFIGURED
static const char *TAG = "lua_board_mgr";
#endif

#if CONFIG_LUA_MODULE_BOARD_MANAGER_DISPLAY_SHAPE_CIRCLE
#define BM_DISPLAY_SHAPE         "circle"
#define BM_DISPLAY_CORNER_RADIUS 0
#elif CONFIG_LUA_MODULE_BOARD_MANAGER_DISPLAY_SHAPE_ROUNDED_RECT
#define BM_DISPLAY_SHAPE         "rounded_rect"
#define BM_DISPLAY_CORNER_RADIUS CONFIG_LUA_MODULE_BOARD_MANAGER_DISPLAY_CORNER_RADIUS
#else
#define BM_DISPLAY_SHAPE         "rect"
#define BM_DISPLAY_CORNER_RADIUS 0
#endif

#if CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ORIENTATION_CONFIGURED
#if CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_MIRROR_X
#define BM_CAMERA_MIRROR_X 1
#else
#define BM_CAMERA_MIRROR_X 0
#endif
#if CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_FACING_FRONT
#define BM_CAMERA_FACING "front"
#elif CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_FACING_EXTERNAL
#define BM_CAMERA_FACING "external"
#else
#define BM_CAMERA_FACING "back"
#endif
#endif

static int push_err(lua_State *L, esp_err_t err, const char *msg)
{
    lua_pushnil(L);
    if (msg) {
        lua_pushfstring(L, "%s: %s", msg, esp_err_to_name(err));
    } else {
        lua_pushstring(L, esp_err_to_name(err));
    }
    return 2;
}

static int lua_bm_get_board_info(lua_State *L)
{
#if !CONFIG_IDF_TARGET_LINUX
    esp_board_info_t info = {0};
    esp_err_t err = esp_board_manager_get_board_info(&info);
    if (err != ESP_OK) {
        return push_err(L, err, "get_board_info");
    }
    lua_newtable(L);
    lua_pushstring(L, info.name         ? info.name         : "");
    lua_setfield(L, -2, "name");
    lua_pushstring(L, info.chip         ? info.chip         : "");
    lua_setfield(L, -2, "chip");
    lua_pushstring(L, info.version      ? info.version      : "");
    lua_setfield(L, -2, "version");
    lua_pushstring(L, info.description  ? info.description  : "");
    lua_setfield(L, -2, "description");
    lua_pushstring(L, info.manufacturer ? info.manufacturer : "");
    lua_setfield(L, -2, "manufacturer");
    return 1;
#else
    return push_err(L, ESP_ERR_NOT_SUPPORTED, "get_board_info");
#endif
}

static int lua_bm_get_camera_paths(lua_State *L)
{
#if !CONFIG_IDF_TARGET_LINUX && CONFIG_ESP_BOARD_DEV_CAMERA_SUPPORT
    /* Query only: the board owns the camera and its lifetime. */
    dev_camera_handle_t *camera = NULL;
    esp_err_t err = esp_board_manager_get_device_handle(ESP_BOARD_DEVICE_NAME_CAMERA, (void **)&camera);
    if (err != ESP_OK) {
        return push_err(L, err, "get_camera_paths");
    }
    if (camera == NULL || camera->dev_path == NULL) {
        return push_err(L, ESP_ERR_NOT_FOUND, "get_camera_paths");
    }

    lua_newtable(L);
    lua_pushstring(L, camera->dev_path);
    lua_setfield(L, -2, "dev_path");
    if (camera->meta_path != NULL) {
        lua_pushstring(L, camera->meta_path);
        lua_setfield(L, -2, "meta_path");
    }
    return 1;
#else
    return push_err(L, ESP_ERR_NOT_SUPPORTED, "get_camera_paths");
#endif
}

static int lua_bm_get_display_shape(lua_State *L)
{
    lua_createtable(L, 0, 2);
    lua_pushstring(L, BM_DISPLAY_SHAPE);
    lua_setfield(L, -2, "shape");
    lua_pushinteger(L, BM_DISPLAY_CORNER_RADIUS);
    lua_setfield(L, -2, "corner_radius");
    return 1;
}

#if CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_ORIENTATION_CONFIGURED
static bool parse_signed_axis(const char *spec, int vec[3])
{
    memset(vec, 0, 3 * sizeof(int));
    if (spec == NULL || (spec[0] != '+' && spec[0] != '-') || spec[2] != '\0') {
        return false;
    }
    int sign = spec[0] == '+' ? 1 : -1;
    if (spec[1] == 'x') {
        vec[0] = sign;
        return true;
    }
    if (spec[1] == 'y') {
        vec[1] = sign;
        return true;
    }
    if (spec[1] == 'z') {
        vec[2] = sign;
        return true;
    }
    return false;
}

static bool valid_rhs_basis(const char *ax, const char *ay, const char *az)
{
    int vx[3];
    int vy[3];
    int vz[3];
    if (!parse_signed_axis(ax, vx) || !parse_signed_axis(ay, vy) || !parse_signed_axis(az, vz)) {
        return false;
    }
    int det = vx[0] * (vy[1] * vz[2] - vy[2] * vz[1]) -
              vx[1] * (vy[0] * vz[2] - vy[2] * vz[0]) +
              vx[2] * (vy[0] * vz[1] - vy[1] * vz[0]);
    return det == 1;
}
#endif

static int lua_bm_get_orientation(lua_State *L)
{
#if !CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_ORIENTATION_CONFIGURED && \
    !CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ORIENTATION_CONFIGURED
    return push_err(L, ESP_ERR_NOT_SUPPORTED, "get_orientation");
#else
#if CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_ORIENTATION_CONFIGURED
    if (!valid_rhs_basis(CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_AXIS_X,
                         CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_AXIS_Y,
                         CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_AXIS_Z)) {
        ESP_LOGE(TAG, "Invalid IMU axis mapping in Kconfig");
        return push_err(L, ESP_ERR_INVALID_STATE, "get_orientation");
    }
#endif
#if CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ORIENTATION_CONFIGURED
    int rot = CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ROTATION;
    if (rot != 0 && rot != 90 && rot != 180 && rot != 270) {
        ESP_LOGE(TAG, "Invalid camera rotation in Kconfig: %d", rot);
        return push_err(L, ESP_ERR_INVALID_STATE, "get_orientation");
    }
#endif

    lua_newtable(L);
#if CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_ORIENTATION_CONFIGURED
    lua_createtable(L, 0, 4);
    lua_pushstring(L, "display_rhs");
    lua_setfield(L, -2, "frame");
    lua_pushstring(L, CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_AXIS_X);
    lua_setfield(L, -2, "x");
    lua_pushstring(L, CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_AXIS_Y);
    lua_setfield(L, -2, "y");
    lua_pushstring(L, CONFIG_LUA_MODULE_BOARD_MANAGER_IMU_AXIS_Z);
    lua_setfield(L, -2, "z");
    lua_setfield(L, -2, "imu");
#endif
#if CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ORIENTATION_CONFIGURED
    lua_createtable(L, 0, 3);
    lua_pushinteger(L, CONFIG_LUA_MODULE_BOARD_MANAGER_CAMERA_ROTATION);
    lua_setfield(L, -2, "rotation");
    lua_pushboolean(L, BM_CAMERA_MIRROR_X);
    lua_setfield(L, -2, "mirror_x");
    lua_pushstring(L, BM_CAMERA_FACING);
    lua_setfield(L, -2, "facing");
    lua_setfield(L, -2, "camera");
#endif
    return 1;
#endif
}

int luaopen_board_manager(lua_State *L)
{
    static const luaL_Reg funcs[] = {
        {"get_board_info",    lua_bm_get_board_info},
        {"get_camera_paths",  lua_bm_get_camera_paths},
        {"get_display_shape", lua_bm_get_display_shape},
        {"get_orientation",   lua_bm_get_orientation},
        {NULL, NULL},
    };

    luaL_newlib(L, funcs);
    return 1;
}

esp_err_t lua_module_board_manager_register(claw_lua_runtime_handle_t runtime)
{
    return claw_lua_runtime_register_module(runtime, "board_manager", luaopen_board_manager, NULL, NULL);
}

CLAW_LUA_MODULE_DEFINE(lua_module_board_manager_desc, "board_manager", lua_module_board_manager_register);
