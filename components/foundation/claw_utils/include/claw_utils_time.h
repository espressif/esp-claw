/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Get the current system wall-clock time in milliseconds since the Unix epoch
 *
 * @return Current epoch timestamp in milliseconds
 */
int64_t claw_utils_time_now_ms(void);

#ifdef __cplusplus
}
#endif
