/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "canvas2d.h"
#include "canvas2d_image.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Largest vertex count addressable by 16-bit indices
 */
#define CANVAS2D_MESH_MAX_VERTICES 65535

/**
 * @brief Maximum absolute texture coordinate accepted by canvas2d_draw_mesh
 */
#define CANVAS2D_MESH_UV_LIMIT 1e6f

/**
 * @brief Column-major 4x4 matrix transforming column vectors, element (row, col) at m[col * 4 + row]
 */
typedef struct {
    float m[16];
} canvas2d_mat4_t;

/**
 * @brief Set a matrix to identity
 *
 * @param[out] out  Matrix
 */
void canvas2d_mat4_identity(canvas2d_mat4_t *out);

/**
 * @brief Compute out = a * b; out may alias a or b
 *
 * @param[out] out  Product
 * @param[in]  a    Left factor
 * @param[in]  b    Right factor
 */
void canvas2d_mat4_multiply(canvas2d_mat4_t *out, const canvas2d_mat4_t *a, const canvas2d_mat4_t *b);

/**
 * @brief Right-multiply by a translation
 *
 * @param[in,out] m  Matrix
 * @param[in]     x  X offset
 * @param[in]     y  Y offset
 * @param[in]     z  Z offset
 */
void canvas2d_mat4_translate(canvas2d_mat4_t *m, float x, float y, float z);

/**
 * @brief Right-multiply by a counter-clockwise rotation about an axis
 *
 * @param[in,out] m        Matrix
 * @param[in]     radians  Angle in radians
 * @param[in]     x        Axis X
 * @param[in]     y        Axis Y
 * @param[in]     z        Axis Z
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  The axis has zero length
 */
esp_err_t canvas2d_mat4_rotate(canvas2d_mat4_t *m, float radians, float x, float y, float z);

/**
 * @brief Right-multiply by a scale
 *
 * @param[in,out] m  Matrix
 * @param[in]     x  X factor
 * @param[in]     y  Y factor
 * @param[in]     z  Z factor
 */
void canvas2d_mat4_scale(canvas2d_mat4_t *m, float x, float y, float z);

/**
 * @brief Set a right-handed perspective projection mapping view depth near..far to clip z -w..w
 *
 * @param[out] out     Matrix
 * @param[in]  fovy    Vertical field of view in radians, in (0, pi)
 * @param[in]  aspect  Width / height, positive
 * @param[in]  near    Near plane distance, positive
 * @param[in]  far     Far plane distance, greater than near
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  A parameter is out of range
 */
esp_err_t canvas2d_mat4_perspective(canvas2d_mat4_t *out, float fovy, float aspect, float near, float far);

/**
 * @brief Set a right-handed view matrix looking from eye toward target
 *
 * @param[out] out     Matrix
 * @param[in]  eye     Camera position
 * @param[in]  target  Point to look at
 * @param[in]  up      Up direction, not parallel to the view direction
 *
 * @return
 *       - ESP_OK               On success
 *       - ESP_ERR_INVALID_ARG  eye equals target or up is parallel to the view direction
 */
esp_err_t canvas2d_mat4_look_at(canvas2d_mat4_t *out, const float eye[3], const float target[3], const float up[3]);

/**
 * @brief Depth buffer with one 16-bit value per canvas pixel; 0 is the near plane, 0xFFFF the far plane
 */
typedef struct {
    uint16_t *values; /*!< Borrowed width * height values in row order */
    int width;        /*!< Width, equal to the canvas width */
    int height;       /*!< Height, equal to the canvas height */
} canvas2d_depth_t;

/**
 * @brief Indexed triangle mesh with borrowed vertex arrays
 */
typedef struct {
    const float *positions;         /*!< x, y, z per vertex */
    const float *normals;           /*!< Optional unit x, y, z per vertex; NULL lights each face flat */
    const float *uvs;               /*!< Optional u, v per vertex; 0..1 spans the texture once and repeats */
    const canvas2d_color_t *colors; /*!< Optional per-vertex color; alpha is ignored */
    size_t vertex_count;            /*!< Vertex count, at most CANVAS2D_MESH_MAX_VERTICES */
    const uint16_t *indices;        /*!< Three indices per triangle, counter-clockwise when front-facing; NULL
                                         draws consecutive vertex triples */
    size_t index_count;             /*!< Index count, a multiple of three */
    const float *bounds;            /*!< Optional finite object-space AABB [min_x, min_y, min_z, max_x, max_y, max_z]
                                         for mesh-level frustum culling */
    bool prevalidated;              /*!< True when caller guarantees finite positions, unit normals, UVs within
                                         [-CANVAS2D_MESH_UV_LIMIT, CANVAS2D_MESH_UV_LIMIT], and all indices <
                                         vertex_count; skips per-frame validation (invalid indices are UB) */
} canvas2d_mesh_t;

/**
 * @brief Faces skipped before rasterization
 */
typedef enum {
    CANVAS2D_CULL_BACK = 0, /*!< Skip clockwise (back-facing) triangles */
    CANVAS2D_CULL_NONE,     /*!< Draw both sides */
    CANVAS2D_CULL_FRONT,    /*!< Skip counter-clockwise (front-facing) triangles */
} canvas2d_cull_t;

/**
 * @brief Mesh drawing options
 */
typedef struct {
    canvas2d_mat4_t model;             /*!< Object to world transform; normals use its upper 3x3, so scale uniformly */
    canvas2d_mat4_t view_projection;   /*!< World to clip transform */
    float viewport[4];                 /*!< x, y, width, height in user coordinates; zero size selects the canvas,
                                            ignoring the transform */
    canvas2d_depth_t *depth;           /*!< Optional depth buffer for testing and writing; NULL draws in index order */
    const canvas2d_image_t *texture;   /*!< Optional texture sampled at uvs, nearest texel; ARGB8888 texels with alpha
                                            below 128 are discarded */
    canvas2d_color_t color;            /*!< Base color multiplying vertex colors and texels */
    canvas2d_cull_t cull;              /*!< Face culling */
    bool lighting;                     /*!< Apply Lambert lighting */
    float light_direction[3];          /*!< World direction toward the light, used when lighting */
    canvas2d_color_t light_color;      /*!< Directional light color */
    canvas2d_color_t ambient;          /*!< Ambient light color */
    bool fog;                          /*!< Blend toward fog_color with view distance */
    canvas2d_color_t fog_color;        /*!< Fog color */
    float fog_near;                    /*!< Clip w where fog starts */
    float fog_far;                     /*!< Clip w where fog is opaque, greater than fog_near */
} canvas2d_mesh_options_t;

/**
 * @brief Transform, clip, light and rasterize a triangle mesh
 *
 *        Clip space follows OpenGL: visible points satisfy -w <= x, y, z <= w, and y points up on screen.
 *        Triangles are clipped to the near and far planes, filled without anti-aliasing so shared edges
 *        cover each pixel exactly once, and opaque.
 *
 * @param[in]  handle         Canvas handle
 * @param[in]  mesh           Mesh
 * @param[in]  options        Options
 * @param[out] ret_triangles  Optional count of rasterized triangles after culling and clipping
 *
 * @return
 *       - ESP_OK                On success
 *       - ESP_ERR_INVALID_ARG   NULL argument, non-finite matrix or vertex data, index out of range, index count
 *                               not a multiple of three, fog range invalid, or depth size mismatch
 *       - ESP_ERR_INVALID_SIZE  Too many vertices, or an invalid texture buffer
 *       - ESP_ERR_NO_MEM        Out of memory for transformed vertices
 *       - ESP_ERR_NOT_SUPPORTED A viewport is given while the transform is not axis-aligned with positive scale
 */
esp_err_t canvas2d_draw_mesh(canvas2d_handle_t handle, const canvas2d_mesh_t *mesh,
                             const canvas2d_mesh_options_t *options, size_t *ret_triangles);

#ifdef __cplusplus
}
#endif
