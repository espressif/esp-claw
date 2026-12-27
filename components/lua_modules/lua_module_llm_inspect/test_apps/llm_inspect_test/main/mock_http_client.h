/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

void mock_http_reset(void);
void mock_http_pause_inspection(bool pause);
bool mock_http_inspection_started(void);
unsigned mock_http_active(void);

#ifdef __cplusplus
}
#endif
