/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Register an explicit callback invoked when onboard DATA storage is unavailable at boot
 *
 * @param[in] cb   Callback function, or NULL to clear
 * @param[in] ctx  Borrowed user context passed to cb
 */
void mosaico_integration_set_storage_unavailable_cb(void (*cb)(esp_err_t error, void *ctx), void *ctx);

#ifdef __cplusplus
}
#endif
