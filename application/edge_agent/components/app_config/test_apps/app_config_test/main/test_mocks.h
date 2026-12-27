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

void mock_nvs_set_active(bool active);
void mock_nvs_reset(void);
void mock_nvs_fail_write(const char *key);
void mock_nvs_fail_commit(void);
unsigned mock_nvs_writes(void);

void mock_task_set_active(bool active);
void mock_fail_next_task(void);
unsigned mock_active_tasks(void);

#ifdef __cplusplus
}
#endif
