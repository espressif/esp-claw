/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include <stdint.h>
#include <string.h>
#include "esp_heap_caps.h"

void *__real_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps);

// The IDF linux port forwards to C11 aligned_alloc(), which (and ASan) requires a size that is a multiple of the
// alignment. Chip heaps accept any size, so round up here instead of in every caller.
void *__wrap_heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps)
{
    size_t remainder = alignment ? size % alignment : 0;
    if (remainder && size > SIZE_MAX - (alignment - remainder)) {
        return NULL;
    }
    return __real_heap_caps_aligned_alloc(alignment, remainder ? size + alignment - remainder : size, caps);
}

// The real calloc reaches aligned_alloc() inside its own object file, where --wrap does not apply.
void *__wrap_heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps)
{
    if (size && n > SIZE_MAX / size) {
        return NULL;
    }
    void *ptr = __wrap_heap_caps_aligned_alloc(alignment, n * size, caps);
    if (ptr) {
        memset(ptr, 0, n * size);
    }
    return ptr;
}
