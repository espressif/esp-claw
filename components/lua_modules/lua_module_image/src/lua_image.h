/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "claw_lua_module.h"
#include "claw_lua_module_registry.h"

#include <stdint.h>

#include "esp_err.h"
#include "lua_image_convert.h"
#include "lua.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Maximum allowed PNG snapshot file size in bytes
 */
#define LUA_IMAGE_SNAPSHOT_MAX_BYTES (4 * 1024 * 1024)

/**
 * @brief Maximum allowed PNG snapshot width or height in pixels
 */
#define LUA_IMAGE_SNAPSHOT_MAX_DIMENSION 4096

/**
 * @brief Public metadata carried by an image.frame userdata
 */
typedef struct {
    int width;            /*!< Image width in pixels */
    int height;           /*!< Image height in pixels */
    size_t bytes;         /*!< Buffer size in bytes */
    int64_t timestamp_us; /*!< Capture timestamp in microseconds */
    char pixel_format[8]; /*!< NUL-terminated FOURCC string (e.g. "RGBP", "YUYV", "JPEG") */
} lua_image_frame_info_t;

/**
 * @brief Borrowed view into an existing image.frame userdata
 *
 *        Valid only for the duration of the C call that borrowed it. Do not retain data
 *        after returning to Lua.
 */
typedef struct {
    const uint8_t *data;         /*!< Borrowed pixel or encoded byte buffer */
    size_t bytes;                /*!< Buffer length in bytes */
    lua_image_frame_info_t info; /*!< Frame metadata snapshot */
} lua_image_frame_borrow_t;

/**
 * @brief Release hook supplied by a frame producer
 *
 *        Invoked once when the frame store transitions to the released state via frame:release(),
 *        the to-be-closed (<close>) attribute, or __gc. The producer owns ctx.
 *
 * @param[in] ctx   Opaque context registered with the frame
 * @param[in] data  Buffer pointer originally transferred to the frame store
 */
typedef void (*lua_image_frame_release_fn_t)(void *ctx, const uint8_t *data);

/**
 * @brief Opaque handle to a prepared Lua image.frame userdata
 *
 *        Allocate before borrowing a driver buffer via lua_image_prepare_frame() so that
 *        lua_image_adopt_frame() performs no Lua allocations.
 */
typedef struct lua_image_frame_t *lua_image_frame_handle_t;

/**
 * @brief Allocate and push an empty image.frame userdata onto the Lua stack
 *
 * @param[in] L  Lua state
 *
 * @return Handle to the prepared userdata on top of the stack
 */
lua_image_frame_handle_t lua_image_prepare_frame(lua_State *L);

/**
 * @brief Attach a producer buffer to a prepared image.frame without Lua allocation
 *
 *        On success ownership of data transfers to the shared store. On failure release_cb is
 *        not invoked and the caller retains ownership of data.
 *
 * @param[in] frame        Prepared frame handle from lua_image_prepare_frame()
 * @param[in] data         Producer pixel or encoded buffer
 * @param[in] bytes        Buffer size in bytes
 * @param[in] info         Frame metadata with a supported FOURCC pixel_format
 * @param[in] release_cb   Release hook invoked when the store is released
 * @param[in] release_ctx  Opaque context passed to release_cb
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    frame, data, info, or release_cb is NULL, or frame already owns a store
 *       - ESP_ERR_NOT_SUPPORTED  info->pixel_format is not a supported FOURCC
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_image_adopt_frame(lua_image_frame_handle_t frame, const uint8_t *data, size_t bytes,
                                const lua_image_frame_info_t *info, lua_image_frame_release_fn_t release_cb, void *release_ctx);

/**
 * @brief Push a new image.frame userdata onto the Lua stack
 *
 *        On success one userdata is left on top of the stack and ownership of data transfers
 *        to the shared image store (release_cb is invoked once when the last frame view is
 *        released). On failure nothing is pushed, release_cb is not invoked, and the caller
 *        retains ownership of data.
 *
 * @param[in] L            Lua state
 * @param[in] data         Producer pixel or encoded buffer
 * @param[in] bytes        Buffer size in bytes
 * @param[in] info         Frame metadata with a supported FOURCC pixel_format
 * @param[in] release_cb   Release hook invoked when the store is released
 * @param[in] release_ctx  Opaque context passed to release_cb
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    L, data, info, or release_cb is NULL
 *       - ESP_ERR_NOT_SUPPORTED  info->pixel_format is not a supported FOURCC
 *       - ESP_ERR_NO_MEM         Out of memory
 */
esp_err_t lua_image_push_frame(lua_State *L,
                               const uint8_t *data,
                               size_t bytes,
                               const lua_image_frame_info_t *info,
                               lua_image_frame_release_fn_t release_cb,
                               void *release_ctx);

/**
 * @brief Borrow data and metadata from an image.frame at a Lua stack index
 *
 * @param[in]  L      Lua state
 * @param[in]  index  Lua stack index of the image.frame userdata
 * @param[out] out    Borrowed frame view
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    L or out is NULL, or stack value is not an image.frame userdata
 *       - ESP_ERR_INVALID_STATE  Frame has already been released
 */
esp_err_t lua_image_borrow_frame(lua_State *L, int index, lua_image_frame_borrow_t *out);

/**
 * @brief Read a Lua image.frame and return a view in the requested output format
 *
 * @note Always call lua_image_release_view() when ESP_OK is returned. Borrowed views are
 *       valid only during the current C call and must not be retained.
 *
 * @param[in]  L            Lua state
 * @param[in]  frame_index  Lua stack index of the image.frame userdata
 * @param[in]  format       Requested pixel or encoded format
 * @param[out] out          Output image view
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    out is NULL, or stack value is not an image.frame userdata
 *       - ESP_ERR_INVALID_STATE  Frame or store is released, or no source buffer is available
 *       - Others                 Error from format conversion
 */
esp_err_t lua_image_require_format(lua_State *L, int frame_index, lua_image_format_t format, lua_image_view_t *out);

/**
 * @brief Write a borrowed pixel buffer to an exclusive PNG file and push a Lua metadata result
 *
 *        Uses a job-budgeted row buffer and checks Lua runtime path access and cancellation.
 *        Pixels remain borrowed for the duration of the call.
 *
 * @note Never invoke while holding a display lock.
 *
 * @param[in] L            Lua state
 * @param[in] path         Destination file path ending in ".png"
 * @param[in] pixels       Borrowed source pixel buffer
 * @param[in] width        Image width in pixels
 * @param[in] height       Image height in pixels
 * @param[in] stride       Source row stride in bytes
 * @param[in] format       Source pixel format (RGB565LE, RGB888, or BGR888)
 * @param[in] max_bytes    Maximum output file size in bytes
 * @param[in] captured_us  Capture timestamp in microseconds
 *
 * @return Number of Lua return values pushed onto the stack (1 metadata table on success,
 *         or error tuple from claw_lua_module_error())
 */
int lua_image_write_snapshot(lua_State *L, const char *path, const uint8_t *pixels, uint32_t width,
                             uint32_t height, size_t stride, lua_image_format_t format,
                             size_t max_bytes, int64_t captured_us);

/**
 * @brief Open the image Lua module
 *
 *        Exposes convert, resize, load_file, save_file, receive_frame, and format constants.
 *
 * @param[in] L  Lua state
 *
 * @return Number of Lua return values pushed onto the stack (1, the module table)
 */
int luaopen_image(lua_State *L);

/**
 * @brief Register the image module with the Lua runtime
 *
 * @param[in] runtime  Lua runtime handle
 *
 * @return
 *       - ESP_OK  On success
 *       - Others  Error from claw_lua_runtime_register_module()
 */
esp_err_t lua_module_image_register(claw_lua_runtime_handle_t runtime);

/**
 * @brief Lua module descriptor for the image module
 */
extern const claw_lua_module_desc_t lua_module_image_desc;

#ifdef __cplusplus
}
#endif
