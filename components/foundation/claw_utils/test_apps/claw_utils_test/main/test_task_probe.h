/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Observes claw_task_create()/claw_task_delete() through -Wl,--wrap while keeping real FreeRTOS tasks.

/** Make the next claw_task_create() call fail as if the stack could not be allocated. */
void test_task_fail_next(void);

/** Number of workers successfully created since boot. */
unsigned test_task_created(void);

/** Stack size requested by the most recent claw_task_create() call. */
uint32_t test_task_last_stack_size(void);

/** Wait until every created worker has deleted itself; returns false on timeout. */
bool test_task_wait_idle(uint32_t timeout_ms);
