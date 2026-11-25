/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "lua_image.h"
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include "claw_png.h"
#include "esp_timer.h"
#include "lauxlib.h"

static bool snapshot_cancelled(void *ctx)
{
    return claw_lua_runtime_stop_requested(ctx);
}

int lua_image_write_snapshot(lua_State *L, const char *path, const uint8_t *pixels, uint32_t width,
                             uint32_t height, size_t stride, lua_image_format_t format,
                             size_t maximum, int64_t captured_us)
{
    size_t length = strlen(path);
    if (length < 4 || strcmp(path + length - 4, ".png")) {
        return claw_lua_module_error(L, "invalid_args", "screenshot destination must end in .png");
    }
    if (!claw_lua_runtime_path_access(L, path, true, false)) {
        return claw_lua_module_error(L, "path_denied", "screenshot destination is not writable");
    }
    if (!width || width > LUA_IMAGE_SNAPSHOT_MAX_DIMENSION || !height || height > LUA_IMAGE_SNAPSHOT_MAX_DIMENSION || !maximum || maximum > LUA_IMAGE_SNAPSHOT_MAX_BYTES) {
        return claw_lua_module_error(L, "too_large", "screenshot dimensions or byte budget exceed limits");
    }
    claw_png_format_t png_format;
    if (format == LUA_IMAGE_FORMAT_RGB565LE) {
        png_format = CLAW_PNG_RGB565LE;
    } else if (format == LUA_IMAGE_FORMAT_RGB888) {
        png_format = CLAW_PNG_RGB888;
    } else if (format == LUA_IMAGE_FORMAT_BGR888) {
        png_format = CLAW_PNG_BGR888;
    } else {
        return claw_lua_module_error(L, "not_supported", "screenshot pixel format is unsupported");
    }
    claw_lua_buffer_handle_t row = claw_lua_buffer_new(L);
    if (claw_lua_buffer_resize(row, (size_t)width * 3 + 6) != ESP_OK) {
        return claw_lua_module_error(L, "no_memory", "screenshot allocation budget exceeded");
    }
    const claw_png_config_t config = {
        .path = path, .pixels = pixels, .width = width, .height = height, .stride = stride, .format = png_format,
        .row_buffer = claw_lua_buffer_data(row), .row_capacity = claw_lua_buffer_capacity(row), .max_bytes = maximum,
        .cancelled = snapshot_cancelled, .ctx = L,
    };
    size_t bytes = 0;
    esp_err_t err = claw_png_write(&config, &bytes);
    claw_lua_buffer_release(row);
    if (err != ESP_OK) {
        return claw_lua_module_error(L,
                                     err == ESP_ERR_INVALID_SIZE ? "too_large" : err == ESP_ERR_INVALID_STATE ? "already_exists" :
                                     err == ESP_ERR_NOT_FINISHED ? "cancelled" : "capture_failed", esp_err_to_name(err));
    }
    lua_createtable(L, 0, 6);
    lua_pushstring(L, path); lua_setfield(L, -2, "path");
    lua_pushliteral(L, "image/png"); lua_setfield(L, -2, "mime_type");
    lua_pushinteger(L, width); lua_setfield(L, -2, "width");
    lua_pushinteger(L, height); lua_setfield(L, -2, "height");
    lua_pushinteger(L, bytes); lua_setfield(L, -2, "bytes");
    char timestamp[24]; snprintf(timestamp, sizeof(timestamp), "%" PRId64, captured_us);
    lua_pushstring(L, timestamp); lua_setfield(L, -2, "captured_at_us");
    claw_lua_runtime_log(L, "ui.screenshot", "completed");
    return 1;
}
