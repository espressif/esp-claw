/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Hardware-timer fixture used by the device tests.
#pragma once
#include "claw_lua_runtime.h"

#define THREAD_TEST_ISR_SAMPLES 100

typedef struct {
    unsigned alarms, in_isr, lua_wakeups;
} thread_test_isr_result_t;

esp_err_t thread_test_isr(claw_lua_runtime_handle_t runtime, const claw_execution_context_t *host,
                          thread_test_isr_result_t *result);
