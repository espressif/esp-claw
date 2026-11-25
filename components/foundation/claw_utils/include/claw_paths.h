/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLAW_PATH_DATA = 0,
    CLAW_PATH_SYSTEM,
    CLAW_PATH_ROOT_MAX,
} claw_path_root_t;

typedef esp_err_t (*claw_path_space_provider_t)(void *ctx,
                                                uint64_t *total_bytes,
                                                uint64_t *free_bytes);

esp_err_t claw_paths_set_space_provider(claw_path_root_t root,
                                        claw_path_space_provider_t provider,
                                        void *ctx);
esp_err_t claw_paths_get_space(claw_path_root_t root,
                               uint64_t *total_bytes,
                               uint64_t *free_bytes);

esp_err_t claw_paths_set(claw_path_root_t root, const char *path);
const char *claw_paths_get(claw_path_root_t root);
esp_err_t claw_paths_join(claw_path_root_t root,
                          const char *subpath,
                          char *out,
                          size_t out_size);

#ifdef __cplusplus
}
#endif
