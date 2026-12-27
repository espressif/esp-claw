/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Anti-aliased 2D canvas drawing into a borrowed pixel buffer
 *
 *        Geometry is continuous: pixel (i, j) covers [i, i + 1) x [j, j + 1), so integer rectangles are
 *        pixel-exact and pixel centers lie at half coordinates. Every shape blends each pixel at most once.
 *        A canvas is not thread-safe; use it from one task at a time.
 */
typedef struct canvas2d_t *canvas2d_handle_t;

/**
 * @brief Target pixel format
 */
typedef enum {
    CANVAS2D_FORMAT_RGB565 = 0, /*!< 16-bit RGB565 in native (little-endian) byte order */
    CANVAS2D_FORMAT_BGR888,     /*!< 24-bit pixels stored as blue, green, red bytes */
    CANVAS2D_FORMAT_ARGB8888,   /*!< 32-bit premultiplied-alpha pixels stored as blue, green, red, alpha bytes */
} canvas2d_format_t;

/**
 * @brief Straight (non-premultiplied) 8-bit RGBA color
 */
typedef struct {
    uint8_t r; /*!< Red */
    uint8_t g; /*!< Green */
    uint8_t b; /*!< Blue */
    uint8_t a; /*!< Alpha; 0 is transparent, 255 is opaque */
} canvas2d_color_t;

/**
 * @brief Affine transform mapping (x, y) to (a * x + c * y + e, b * x + d * y + f)
 */
typedef struct {
    float a, b, c, d, e, f;
} canvas2d_affine_t;

/**
 * @brief Stroke end shape for open lines, arcs and paths
 */
typedef enum {
    CANVAS2D_CAP_BUTT = 0, /*!< End exactly at the end point */
    CANVAS2D_CAP_ROUND,    /*!< Half disc beyond the end point */
    CANVAS2D_CAP_SQUARE,   /*!< Half-width square extension beyond the end point */
} canvas2d_cap_t;

/**
 * @brief Corner shape where two path segments meet
 */
typedef enum {
    CANVAS2D_JOIN_MITER = 0, /*!< Sharp corner, beveled past CANVAS2D_MITER_LIMIT */
    CANVAS2D_JOIN_ROUND,     /*!< Circular corner */
    CANVAS2D_JOIN_BEVEL,     /*!< Flat cut corner */
} canvas2d_join_t;

/**
 * @brief Ratio of miter length to stroke width beyond which miter joins are beveled
 */
#define CANVAS2D_MITER_LIMIT 4.0f

/**
 * @brief Maximum number of color stops in one gradient
 */
#define CANVAS2D_GRADIENT_MAX_STOPS 8

/**
 * @brief Number of precomputed colors along a gradient
 */
#define CANVAS2D_GRADIENT_LUT_SIZE 256

/**
 * @brief Depth of the save/restore state stack
 */
#define CANVAS2D_STATE_DEPTH 8

/**
 * @brief Smallest accumulated drawing scale; the transform determinant stays at least its square in magnitude
 */
#define CANVAS2D_SCALE_MIN (1.0f / 1024.0f)

/**
 * @brief Largest accumulated drawing scale; every linear coefficient of the transform stays within it
 */
#define CANVAS2D_SCALE_MAX 1024.0f

/**
 * @brief Gradient kind
 */
typedef enum {
    CANVAS2D_GRADIENT_LINEAR = 0, /*!< Varies along the line from (x0, y0) to (x1, y1) */
    CANVAS2D_GRADIENT_RADIAL,     /*!< Varies with the distance from (x0, y0) up to radius */
} canvas2d_gradient_kind_t;

/**
 * @brief Gradient value object; initialize it with canvas2d_gradient_init_linear() or
 *        canvas2d_gradient_init_radial() and treat the members as read-only
 *
 *        Coordinates are user coordinates under the transform current at draw time. It owns no resources.
 */
typedef struct {
    canvas2d_gradient_kind_t kind;                      /*!< Gradient kind */
    float x0;                                           /*!< Start X or center X */
    float y0;                                           /*!< Start Y or center Y */
    float x1;                                           /*!< End X of a linear gradient */
    float y1;                                           /*!< End Y of a linear gradient */
    float radius;                                       /*!< Radius of a radial gradient */
    canvas2d_color_t lut[CANVAS2D_GRADIENT_LUT_SIZE];   /*!< Straight colors sampled from offset 0 to 1 */
} canvas2d_gradient_t;

/**
 * @brief How a shape is colored and outlined
 */
typedef struct {
    canvas2d_color_t color;              /*!< Solid color, used when gradient is NULL */
    const canvas2d_gradient_t *gradient; /*!< Borrowed gradient used instead of color, or NULL */
    float width;                         /*!< Stroke width in user units for stroke, line and arc calls */
    canvas2d_cap_t cap;                  /*!< End shape of lines, arcs and open path contours */
    canvas2d_join_t join;                /*!< Corner shape of stroked paths */
    bool antialias;                      /*!< false snaps coverage to fully on or off for pixel-art scenes */
} canvas2d_paint_t;

/**
 * @brief Default paint: opaque white, width 1, butt caps, miter joins, anti-aliased
 */
#define CANVAS2D_PAINT_DEFAULT() { \
    .color = {.r = 255, .g = 255, .b = 255, .a = 255}, .gradient = NULL, .width = 1.0f, \
    .cap = CANVAS2D_CAP_BUTT, .join = CANVAS2D_JOIN_MITER, .antialias = true, \
}

/**
 * @brief Gradient color stop
 */
typedef struct {
    float offset;           /*!< Position in [0, 1]; stops must be in non-decreasing order */
    canvas2d_color_t color; /*!< Color at this position */
} canvas2d_stop_t;

/**
 * @brief Dirty-area callback invoked with each modified, clipped pixel rectangle
 */
typedef void (*canvas2d_dirty_cb_t)(void *ctx, int x, int y, int width, int height);

/**
 * @brief Filtered opaque copy with an integer scale, offered to an optional accelerator
 *
 * Offered for smooth transformed draws only, so the accelerator's own filter may differ slightly from the
 * software bilinear result; nearest-neighbor draws always stay exact on the CPU. Source and target share the
 * canvas pixel format and are tightly packed. The scaled block lies inside the target and its clip rectangle.
 */
typedef struct {
    const uint8_t *src;       /*!< Source picture, src_width * src_height pixels */
    int src_width;            /*!< Source picture width in pixels */
    int src_height;           /*!< Source picture height in pixels */
    int src_x;                /*!< Source block left */
    int src_y;                /*!< Source block top */
    int width;                /*!< Source block width */
    int height;               /*!< Source block height */
    uint8_t *dst;             /*!< Target picture, dst_width * dst_height pixels */
    int dst_width;            /*!< Target width in pixels */
    int dst_height;           /*!< Target height in pixels */
    int dst_x;                /*!< Left of the scaled block in the target */
    int dst_y;                /*!< Top of the scaled block in the target */
    int scale;                /*!< Scale factor, at least 1 */
    canvas2d_format_t format; /*!< Shared pixel format */
} canvas2d_accel_copy_t;

/**
 * @brief Accelerated copy callback; returns ESP_OK once the target holds the result, or an error to fall back
 */
typedef esp_err_t (*canvas2d_accel_copy_cb_t)(void *ctx, const canvas2d_accel_copy_t *copy);

/**
 * @brief Allocator in the lua_Alloc style: new_size 0 frees ptr and returns NULL, otherwise reallocates
 */
typedef void *(*canvas2d_alloc_fn_t)(void *ctx, void *ptr, size_t old_size, size_t new_size);

/**
 * @brief Canvas configuration
 */
typedef struct {
    uint8_t *pixels;              /*!< Borrowed target pixels, at least height * stride bytes */
    int width;                    /*!< Target width in pixels, in [1, 32767] */
    int height;                   /*!< Target height in pixels, in [1, 32767] */
    size_t stride;                /*!< Row stride in bytes, at least width * bytes per pixel */
    canvas2d_format_t format;     /*!< Target pixel format */
    canvas2d_dirty_cb_t dirty_cb; /*!< Optional dirty-area callback */
    void *dirty_ctx;              /*!< Context passed to dirty_cb */
    canvas2d_accel_copy_cb_t accel_copy; /*!< Optional accelerator for smooth integer-scaled opaque copies */
    void *accel_ctx;              /*!< Context passed to accel_copy */
} canvas2d_config_t;

/**
 * @brief Create a canvas over a borrowed pixel buffer
 *
 *        Allocates fixed per-row scratch memory; path rasterization grows an edge buffer on demand.
 *
 * @param[in]  config      Canvas configuration, copied by the canvas
 * @param[out] ret_handle  Created canvas handle
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  NULL argument, invalid dimensions, stride or format
 *       - ESP_ERR_NO_MEM       Out of memory
 */
esp_err_t canvas2d_create(const canvas2d_config_t *config, canvas2d_handle_t *ret_handle);

/**
 * @brief Delete a canvas; the pixel buffer is not freed
 *
 * @param[in] handle  Canvas handle, NULL is ignored
 */
void canvas2d_delete(canvas2d_handle_t handle);

/**
 * @brief Retarget the canvas to another buffer with the same geometry and reset the drawing state
 *
 * @param[in] handle  Canvas handle
 * @param[in] pixels  Borrowed target pixels with the configured size and stride
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or pixels is NULL
 */
esp_err_t canvas2d_begin(canvas2d_handle_t handle, uint8_t *pixels);

/**
 * @brief Push the transform and clip rectangle onto the state stack
 *
 * @param[in] handle  Canvas handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  The stack already holds CANVAS2D_STATE_DEPTH states
 */
esp_err_t canvas2d_save(canvas2d_handle_t handle);

/**
 * @brief Pop the most recently saved transform and clip rectangle
 *
 * @param[in] handle  Canvas handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL
 *       - ESP_ERR_INVALID_STATE  The stack is empty
 */
esp_err_t canvas2d_restore(canvas2d_handle_t handle);

/**
 * @brief Move the user-space origin of subsequent drawing by (dx, dy) user units
 *
 * @param[in] handle  Canvas handle
 * @param[in] dx      Horizontal offset, finite
 * @param[in] dy      Vertical offset, finite
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL, an offset is not finite, or the translation leaves the coordinate range
 */
esp_err_t canvas2d_translate(canvas2d_handle_t handle, float dx, float dy);

/**
 * @brief Scale subsequent drawing about the user-space origin
 *
 *        Positions, sizes, stroke widths, font sizes, gradients and clip rectangles given afterwards are in
 *        user units, mapped through the accumulated transform; a later translate() moves by scaled units. A
 *        negative factor mirrors. While the transform is a translation plus a positive uniform scale, shapes use
 *        their analytic rasterizers and text rasterizes at the scaled font size, which must stay within the
 *        font's size range; DFN1 fonts have a fixed size, so drawing them while that scale is not 1 fails with
 *        ESP_ERR_NOT_SUPPORTED. Other transforms flatten shapes into outlines; see canvas2d_rotate() for what
 *        they do not support.
 *
 * @param[in] handle  Canvas handle
 * @param[in] sx      Horizontal factor, finite and non-zero
 * @param[in] sy      Vertical factor, finite and non-zero
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL, a factor is not finite or is zero, or the transform leaves the
 *                              CANVAS2D_SCALE_MIN and CANVAS2D_SCALE_MAX bounds
 */
esp_err_t canvas2d_scale(canvas2d_handle_t handle, float sx, float sy);

/**
 * @brief Rotate subsequent drawing about the user-space origin
 *
 *        Positive angles turn clockwise on screen, like arc angles; multiples of a quarter turn are exact. Under
 *        a rotating, mirroring or non-uniform transform, shapes are flattened into outlines within
 *        CANVAS2D_PATH_TOLERANCE device pixels and stroke widths follow the transform. Shadows, clip rectangles
 *        that would no longer be axis-aligned, mesh viewports that are not axis-aligned with positive scale, and
 *        bitmap fonts fail with ESP_ERR_NOT_SUPPORTED. Placed images that are not axis-aligned with positive
 *        scale are filtered bilinearly.
 *
 * @param[in] handle   Canvas handle
 * @param[in] radians  Angle, finite
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle is NULL, or radians is not finite
 */
esp_err_t canvas2d_rotate(canvas2d_handle_t handle, float radians);

/**
 * @brief Multiply the transform by a matrix applied to subsequent coordinates before the current transform
 *
 * @param[in] handle  Canvas handle
 * @param[in] m       Matrix, finite
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or m is NULL, a value is not finite, or the result leaves the
 *                              CANVAS2D_SCALE_MIN and CANVAS2D_SCALE_MAX bounds or the coordinate range
 */
esp_err_t canvas2d_transform(canvas2d_handle_t handle, const canvas2d_affine_t *m);

/**
 * @brief Replace the transform
 *
 * @param[in] handle  Canvas handle
 * @param[in] m       New user-to-device matrix, finite
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or m is NULL, a value is not finite, or the matrix leaves the
 *                              CANVAS2D_SCALE_MIN and CANVAS2D_SCALE_MAX bounds or the coordinate range
 */
esp_err_t canvas2d_set_transform(canvas2d_handle_t handle, const canvas2d_affine_t *m);

/**
 * @brief Get the current user-to-device transform
 *
 * @param[in]  handle  Canvas handle
 * @param[out] m       Current matrix
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  handle or m is NULL
 */
esp_err_t canvas2d_get_transform(canvas2d_handle_t handle, canvas2d_affine_t *m);

/**
 * @brief Intersect the clip with a rectangle in user coordinates
 *
 *        Clip edges are rounded to the nearest pixel boundary.
 *
 * @param[in] handle  Canvas handle
 * @param[in] x       Left edge
 * @param[in] y       Top edge
 * @param[in] w       Width, non-negative; zero gives an empty clip
 * @param[in] h       Height, non-negative; zero gives an empty clip
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    handle is NULL, a value is not finite, or w or h is negative
 *       - ESP_ERR_NOT_SUPPORTED  The transform rotates, so the clip would not be an axis-aligned rectangle
 */
esp_err_t canvas2d_clip(canvas2d_handle_t handle, float x, float y, float w, float h);

/**
 * @brief Replace every pixel inside the clip rectangle with a color, without blending
 *
 *        ARGB8888 targets store the color premultiplied, so alpha 0 clears to transparent; opaque formats
 *        ignore alpha.
 *
 * @param[in] handle  Canvas handle, NULL is ignored
 * @param[in] color   Color
 */
void canvas2d_clear(canvas2d_handle_t handle, canvas2d_color_t color);

/**
 * @brief Replace the pixels of a rectangle, intersected with the clip, with a color, without blending
 *
 *        Edges are rounded to the nearest pixel boundary; negative sizes extend left or up from (x, y).
 *        Colors are stored as by canvas2d_clear().
 *
 * @param[in] handle  Canvas handle
 * @param[in] x       Left edge
 * @param[in] y       Top edge
 * @param[in] w       Width
 * @param[in] h       Height
 * @param[in] color   Color
 *
 * @return
 *       - ESP_OK                 On success, including when nothing is covered
 *       - ESP_ERR_INVALID_ARG    handle is NULL or a value is not finite
 *       - ESP_ERR_NOT_SUPPORTED  The transform rotates, so the rectangle would not be axis-aligned
 */
esp_err_t canvas2d_clear_rect(canvas2d_handle_t handle, float x, float y, float w, float h, canvas2d_color_t color);

/**
 * @brief Fill a rectangle
 *
 * @param[in] handle  Canvas handle
 * @param[in] x       Left edge
 * @param[in] y       Top edge
 * @param[in] w       Width; non-positive draws nothing
 * @param[in] h       Height; non-positive draws nothing
 * @param[in] paint   Paint
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_fill_rect(canvas2d_handle_t handle, float x, float y, float w, float h, const canvas2d_paint_t *paint);

/**
 * @brief Fill a rounded rectangle; the radius is clamped to half the shorter side
 *
 * @param[in] handle  Canvas handle
 * @param[in] x       Left edge
 * @param[in] y       Top edge
 * @param[in] w       Width; non-positive draws nothing
 * @param[in] h       Height; non-positive draws nothing
 * @param[in] radius  Corner radius; negative values act as 0
 * @param[in] paint   Paint
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_fill_round_rect(canvas2d_handle_t handle, float x, float y, float w, float h, float radius,
                                   const canvas2d_paint_t *paint);

/**
 * @brief Outline a rounded rectangle with paint->width pixels inside its bounds
 *
 * @param[in] handle  Canvas handle
 * @param[in] x       Left edge
 * @param[in] y       Top edge
 * @param[in] w       Width; non-positive draws nothing
 * @param[in] h       Height; non-positive draws nothing
 * @param[in] radius  Outer corner radius; negative values act as 0
 * @param[in] paint   Paint; non-positive width draws nothing
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_stroke_round_rect(canvas2d_handle_t handle, float x, float y, float w, float h, float radius,
                                     const canvas2d_paint_t *paint);

/**
 * @brief Fill the Gaussian-blurred shadow of a rounded rectangle, like a CSS box-shadow
 *
 *        The shadow extends 1.5 * blur pixels past the rectangle, and its total coverage approximates the
 *        sharp rectangle's area.
 *
 * @param[in] handle  Canvas handle
 * @param[in] x       Left edge of the casting rectangle
 * @param[in] y       Top edge of the casting rectangle
 * @param[in] w       Width; non-positive draws nothing
 * @param[in] h       Height; non-positive draws nothing
 * @param[in] radius  Corner radius, clamped to half the shorter side
 * @param[in] blur    Blur radius; the Gaussian standard deviation is blur / 2, below 0.5 the shadow is sharp
 * @param[in] paint   Paint
 *
 * @return
 *       - ESP_OK                 On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG    handle or paint is NULL, or a value is not finite
 *       - ESP_ERR_NOT_SUPPORTED  The transform is not a translation plus a positive uniform scale
 */
esp_err_t canvas2d_fill_shadow(canvas2d_handle_t handle, float x, float y, float w, float h, float radius, float blur,
                               const canvas2d_paint_t *paint);

/**
 * @brief Fill a disc
 *
 * @param[in] handle  Canvas handle
 * @param[in] cx      Center X
 * @param[in] cy      Center Y
 * @param[in] radius  Radius; non-positive draws nothing
 * @param[in] paint   Paint
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_fill_circle(canvas2d_handle_t handle, float cx, float cy, float radius, const canvas2d_paint_t *paint);

/**
 * @brief Outline a circle with paint->width pixels inside its radius
 *
 * @param[in] handle  Canvas handle
 * @param[in] cx      Center X
 * @param[in] cy      Center Y
 * @param[in] radius  Outer radius; non-positive draws nothing
 * @param[in] paint   Paint; non-positive width draws nothing
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_stroke_circle(canvas2d_handle_t handle, float cx, float cy, float radius, const canvas2d_paint_t *paint);

/**
 * @brief Stroke a circular arc centered on its radius
 *
 *        Angles are radians increasing clockwise from the positive X axis. A sweep of at least a full turn
 *        draws a full ring; a negative sweep wraps clockwise through a full turn.
 *
 * @param[in] handle  Canvas handle
 * @param[in] cx      Center X
 * @param[in] cy      Center Y
 * @param[in] radius  Radius of the stroke center line; non-positive draws nothing
 * @param[in] start   Start angle, finite
 * @param[in] end     End angle, finite
 * @param[in] paint   Paint; uses width and cap
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_arc(canvas2d_handle_t handle, float cx, float cy, float radius, float start, float end,
                       const canvas2d_paint_t *paint);

/**
 * @brief Stroke a straight line segment
 *
 * @param[in] handle  Canvas handle
 * @param[in] x0      Start X
 * @param[in] y0      Start Y
 * @param[in] x1      End X
 * @param[in] y1      End Y
 * @param[in] paint   Paint; uses width and cap
 *
 * @return
 *       - ESP_OK               On success, including when nothing is drawn
 *       - ESP_ERR_INVALID_ARG  handle or paint is NULL, or a value is not finite
 */
esp_err_t canvas2d_line(canvas2d_handle_t handle, float x0, float y0, float x1, float y1, const canvas2d_paint_t *paint);

/**
 * @brief Fill a polygon with the nonzero winding rule
 *
 * @param[in] handle  Canvas handle
 * @param[in] xy      Interleaved vertex coordinates x0, y0, x1, y1, ...
 * @param[in] count   Number of vertices; fewer than three draws nothing
 * @param[in] paint   Paint
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   handle, paint or xy is NULL, or a coordinate is not finite
 *       - ESP_ERR_INVALID_SIZE  The polygon needs more edges than the rasterizer allows
 *       - ESP_ERR_NO_MEM        Out of memory for the edge buffer
 */
esp_err_t canvas2d_fill_polygon(canvas2d_handle_t handle, const float *xy, size_t count, const canvas2d_paint_t *paint);

/**
 * @brief Initialize a linear gradient between two points
 *
 *        Colors interpolate in premultiplied space and extend past both ends.
 *
 * @param[out] gradient  Gradient to initialize
 * @param[in]  x0        Start X, where offset 0 lies
 * @param[in]  y0        Start Y
 * @param[in]  x1        End X, where offset 1 lies
 * @param[in]  y1        End Y
 * @param[in]  stops     Color stops
 * @param[in]  count     Number of stops in [1, CANVAS2D_GRADIENT_MAX_STOPS]
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  NULL argument, invalid stop count, coincident end points, non-finite value or offsets
 *                              outside [0, 1] or unordered
 */
esp_err_t canvas2d_gradient_init_linear(canvas2d_gradient_t *gradient, float x0, float y0, float x1, float y1,
                                        const canvas2d_stop_t *stops, size_t count);

/**
 * @brief Initialize a radial gradient from a center outward
 *
 * @param[out] gradient  Gradient to initialize
 * @param[in]  cx        Center X, where offset 0 lies
 * @param[in]  cy        Center Y
 * @param[in]  radius    Radius where offset 1 lies, positive
 * @param[in]  stops     Color stops
 * @param[in]  count     Number of stops in [1, CANVAS2D_GRADIENT_MAX_STOPS]
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  NULL argument, invalid stop count, non-positive radius, non-finite value or offsets
 *                              outside [0, 1] or unordered
 */
esp_err_t canvas2d_gradient_init_radial(canvas2d_gradient_t *gradient, float cx, float cy, float radius,
                                        const canvas2d_stop_t *stops, size_t count);

#ifdef __cplusplus
}
#endif
