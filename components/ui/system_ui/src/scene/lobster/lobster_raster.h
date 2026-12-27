/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include "lobster_meshes.h"
#include "lobster_scene.h"

typedef struct {
    float x, y;
} lobster_point_t;
typedef struct {
    float a, b, c, d, tx, ty;
} lobster_matrix_t;
typedef struct {
    float ymin, ymax, x, slope;
} lobster_edge_t;
typedef struct {
    uint16_t *pixels;
    uint8_t *alpha;
    unsigned width, height;
    lobster_point_t points[LOBSTER_MAX_VERTICES];
    lobster_point_t expanded[LOBSTER_MAX_VERTICES];
    float crossings[LOBSTER_MAX_VERTICES];
    int16_t coverage[LOBSTER_SURFACE_WIDTH + 1];
    lobster_edge_t edges[LOBSTER_MAX_VERTICES];
    uint16_t order[LOBSTER_MAX_VERTICES];
    uint16_t active[LOBSTER_MAX_VERTICES];
    uint32_t events[(LOBSTER_SURFACE_WIDTH + 32) / 32];
} lobster_raster_t;

uint16_t lobster_rgb(unsigned r, unsigned g, unsigned b);
void lobster_raster_clear(lobster_raster_t *r, uint16_t color);
lobster_matrix_t lobster_matrix(float x, float y, float angle, float dx, float dy, float sx, float sy);
lobster_matrix_t lobster_compose(lobster_matrix_t parent, lobster_matrix_t child);
void lobster_raster_attachment(lobster_raster_t *r, lobster_matrix_t matrix, const uint8_t *rgba);
void lobster_raster_mesh(lobster_raster_t *r, const lobster_mesh_t *mesh, lobster_matrix_t matrix,
                         uint16_t color, uint16_t stroke, float line_width, unsigned opacity);
void lobster_raster_ellipse(lobster_raster_t *r, lobster_matrix_t matrix, float x, float y,
                            float rx, float ry, uint16_t color, uint16_t stroke,
                            float line_width, unsigned opacity);
