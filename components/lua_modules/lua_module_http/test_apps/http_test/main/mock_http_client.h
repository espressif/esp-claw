/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void mock_http_reset(void);
void mock_http_advance_time(int64_t us);
unsigned mock_http_active(void);
unsigned mock_http_calls(void);

#ifdef __cplusplus
}
#endif
