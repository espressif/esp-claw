/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>
#include "display_dirty.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Framebuffer pair compared by display_diff_region()
 */
typedef struct {
    const uint8_t *draw;    /*!< Framebuffer holding the new frame */
    const uint8_t *visible; /*!< Framebuffer holding the image on the panel; same layout and alignment as draw */
    size_t stride;          /*!< Bytes per row */
    size_t bytes_per_pixel; /*!< Bytes per pixel */
} display_diff_frames_t;

/**
 * @brief Narrow a dirty region to the pixels that differ between two framebuffers
 *
 *        Each dirty rectangle is compared in bands of rows; every band with a change marks the bounding box of
 *        its changed pixels, and the marks merge like any dirty region.
 *
 * @param[in]  frames   Framebuffers to compare
 * @param[in]  dirty    Area the new frame drew
 * @param[out] changed  Area whose pixels differ; empty when the frame repeats the visible image
 */
void display_diff_region(const display_diff_frames_t *frames, const display_dirty_region_t *dirty,
                         display_dirty_region_t *changed);

#ifdef __cplusplus
}
#endif
