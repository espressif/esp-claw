/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "canvas2d.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct display_accel_t *display_accel_handle_t;

/**
 * @brief Create a hardware accelerator for scaled opaque copies into a display canvas
 *
 * @param[out] ret_accel  Accelerator handle
 *
 * @return
 *       - ESP_OK                 On success
 *       - ESP_ERR_INVALID_ARG    ret_accel is NULL
 *       - ESP_ERR_NOT_SUPPORTED  The target has no copy engine
 *       - ESP_ERR_NO_MEM         Allocation failed
 *       - Others                 Error from the copy engine driver
 */
esp_err_t display_accel_create(display_accel_handle_t *ret_accel);

/**
 * @brief Release an accelerator; NULL is ignored
 */
void display_accel_delete(display_accel_handle_t accel);

/**
 * @brief canvas2d_accel_copy_cb_t implementation; ctx is a display_accel_handle_t
 *
 * Blocks until the copy is in the target. Returns an error without touching the target when the copy is
 * too small to pay off, unsupported, or the engine failed before; canvas2d then copies in software.
 */
esp_err_t display_accel_copy(void *ctx, const canvas2d_accel_copy_t *copy);

#ifdef __cplusplus
}
#endif
