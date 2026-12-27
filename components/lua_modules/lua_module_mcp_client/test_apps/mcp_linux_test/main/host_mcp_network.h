/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include "claw_paths.h"

#ifdef __cplusplus
extern "C" {
#endif

void host_set_path_root(claw_path_root_t root, const char *path);
void host_http_reset(void);
unsigned host_http_calls(void);
unsigned host_http_active(void);
void host_http_pause(bool value);
bool host_http_started(void);

#ifdef __cplusplus
}
#endif
