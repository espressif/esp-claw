/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdatomic.h>
#include <stdint.h>

#include "agent_host.h"
#include "esp_timer.h"

#define AGENT_HOST_TEST_TIMEOUT_MS 3000
#define AGENT_HOST_TEST_STOP_MS    3000

// Poll cond for up to AGENT_HOST_TEST_TIMEOUT_MS; the caller asserts cond afterwards.
#define AGENT_HOST_TEST_POLL(cond)                                                                                    \
    do {                                                                                                               \
        const int64_t poll_start_us = esp_timer_get_time();                                                            \
        while (!(cond) && esp_timer_get_time() - poll_start_us < AGENT_HOST_TEST_TIMEOUT_MS * 1000LL) {                \
            agent_host_test_sleep_ms(1);                                                                               \
        }                                                                                                              \
    } while (0)

extern const claw_execution_context_t agent_host_test_console;

void agent_host_test_sleep_ms(uint32_t ms);

void agent_host_test_wait_counter(atomic_uint *counter, unsigned expected);

/* Create and open a persistent Session owned by ctx. */
uint32_t agent_host_test_new_session(agent_host_handle_t handle, const claw_execution_context_t *ctx);

/* Respond to request, retrying while the publication of INPUT_REQUESTED is still in flight. */
esp_err_t agent_host_test_respond(agent_host_handle_t handle, const claw_execution_context_t *ctx, uint32_t id,
                                  uint32_t request, const char *text);
