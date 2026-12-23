/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * @brief Largest image, in pixels, that conversions and frames accept
 */
#define LUA_IMAGE_MAX_PIXELS (1920U * 1080U)

/**
 * @brief Alignment of frame buffers that lua_image allocates; encoders read buffers aligned to it in place
 */
#define LUA_IMAGE_FRAME_ALIGNMENT 16U

#define LUA_IMAGE_FOURCC_RGB565LE "RGBP" /*!< RGB565, little-endian */
#define LUA_IMAGE_FOURCC_RGB565BE "RGBR" /*!< RGB565, big-endian */
#define LUA_IMAGE_FOURCC_RGB888   "RGB3" /*!< Red, green, blue bytes */
#define LUA_IMAGE_FOURCC_RGBA8888 "RGBA" /*!< Red, green, blue and straight alpha bytes */
#define LUA_IMAGE_FOURCC_BGR888   "BGR3" /*!< Blue, green, red bytes */
#define LUA_IMAGE_FOURCC_GRAY8    "GREY" /*!< 8-bit luma */
#define LUA_IMAGE_FOURCC_Y800     "Y800" /*!< Accepted alias of GREY */
#define LUA_IMAGE_FOURCC_YUYV     "YUYV" /*!< Packed YUV 4:2:2, Y0 U Y1 V */
#define LUA_IMAGE_FOURCC_UYVY     "UYVY" /*!< Packed YUV 4:2:2, U Y0 V Y1 */
#define LUA_IMAGE_FOURCC_JPEG     "JPEG" /*!< JPEG still image */
#define LUA_IMAGE_FOURCC_MJPEG    "MJPG" /*!< Motion JPEG frame */

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Pixel or encoded image format
 */
typedef enum {
    LUA_IMAGE_FORMAT_RGB565LE,
    LUA_IMAGE_FORMAT_RGB565BE,
    LUA_IMAGE_FORMAT_RGB888,
    LUA_IMAGE_FORMAT_RGBA8888,
    LUA_IMAGE_FORMAT_BGR888,
    LUA_IMAGE_FORMAT_GRAY8,
    LUA_IMAGE_FORMAT_YUYV,
    LUA_IMAGE_FORMAT_UYVY,
    LUA_IMAGE_FORMAT_JPEG,
    LUA_IMAGE_FORMAT_MJPEG,
    LUA_IMAGE_FORMAT_COUNT,
} lua_image_format_t;

/**
 * @brief Map a FOURCC string to a format
 *
 * @param[in]  fourcc  NUL-terminated FOURCC; LUA_IMAGE_FOURCC_Y800 maps to LUA_IMAGE_FORMAT_GRAY8
 * @param[out] out     Format
 *
 * @return
 *       - true   fourcc names a supported format
 *       - false  fourcc or out is NULL, or the FOURCC is not supported
 */
bool lua_image_format_from_fourcc(const char *fourcc, lua_image_format_t *out);

/**
 * @brief Converted or borrowed image view returned by lua_image_get_view().
 *
 * When @c owned is true the buffer was allocated by lua_image and must
 * be released via lua_image_release_view(). When false the view
 * borrows the underlying source buffer.
 */
typedef struct {
    const uint8_t *data;              ///< Borrowed or owned image data pointer
    size_t bytes;                     ///< Data size in bytes
    int width;                        ///< Image width in pixels
    int height;                       ///< Image height in pixels
    lua_image_format_t format;        ///< Requested output format
    bool owned;                       ///< True when data must be released through lua_image_release_view()
    char source_format[8];            ///< Original frame pixel_format string
} lua_image_view_t;

/**
 * @brief Release a view returned by lua_image_get_view()
 *
 * @param[in] view  View to release; owned data is freed and the view is cleared
 */
void lua_image_release_view(lua_image_view_t *view);

#ifdef __cplusplus
}
#endif
