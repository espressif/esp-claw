/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
static inline void *heap_caps_malloc(size_t bytes, int caps)
{
    (void)caps;
    return malloc(bytes);
}

static inline void *heap_caps_aligned_alloc(size_t alignment, size_t size, int caps)
{
    (void)caps; return aligned_alloc(alignment, (size + alignment - 1) & ~(alignment - 1));
}

static inline void heap_caps_free(void *pointer)
{
    free(pointer);
}
#define MALLOC_CAP_DEFAULT 1
#define MALLOC_CAP_INTERNAL 2
#define MALLOC_CAP_SPIRAM 4
#define MALLOC_CAP_DMA 8
#define MALLOC_CAP_8BIT 16
#define MALLOC_CAP_32BIT 32
#define MALLOC_CAP_IRAM_8BIT 64
#define MALLOC_CAP_RTCRAM 128
#define MALLOC_CAP_RETENTION 256
typedef struct {
    size_t total_free_bytes, total_allocated_bytes, minimum_free_bytes, largest_free_block, allocated_blocks, free_blocks, total_blocks;
} multi_heap_info_t;
static inline size_t heap_caps_get_total_size(uint32_t caps)
{
    (void)caps;
    return 8000000;
}

static inline size_t heap_caps_get_free_size(uint32_t caps)
{
    (void)caps;
    return 7000000;
}

static inline size_t heap_caps_get_minimum_free_size(uint32_t caps)
{
    (void)caps;
    return 6000000;
}

static inline size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    (void)caps;
    return 5000000;
}

static inline void heap_caps_get_info(multi_heap_info_t *info, uint32_t caps)
{
    (void)caps;
    *info = (multi_heap_info_t) {
        .total_free_bytes = 7000000, .total_allocated_bytes = 1000000, .minimum_free_bytes = 6000000, .largest_free_block = 5000000, .allocated_blocks = 10, .free_blocks = 2, .total_blocks = 12
    };
}
