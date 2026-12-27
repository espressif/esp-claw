/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdint.h>
#include "claw_paths.h"

#ifdef __cplusplus
extern "C" {
#endif

void host_set_path_root(claw_path_root_t root, const char *path);
void host_server_reset(void);
void host_advance_time(int64_t us);
void host_server_fail_registration(void);
void host_server_fail_stop(void);
void host_server_fail_start(void);
void host_apps_reset(void);
void host_app_tests(const char *session, const char *stranger, const char *data_root);

#ifdef __cplusplus
}
#endif
