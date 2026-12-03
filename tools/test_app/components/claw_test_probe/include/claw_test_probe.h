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
 * @brief Start counting rising edges on a GPIO with a PCNT unit
 *
 * PCNT only enables the pin's input path, so it can sample a pin that a driver under test is driving through the
 * GPIO matrix without a jumper. One probe exists at a time; it is owned by the Unity task.
 *
 * @param gpio GPIO to sample
 */
void claw_test_probe_start(int gpio);

/**
 * @brief Stop and release the probe; safe to call when no probe is running
 */
void claw_test_probe_stop(void);

/**
 * @brief Read the number of rising edges since start or the last measurement
 */
int claw_test_probe_count(void);

/**
 * @brief Wait until at least one edge arrives, failing the test after timeout_ms
 */
void claw_test_probe_wait_signal(uint32_t timeout_ms);

/**
 * @brief Count rising edges over a fresh window and return the frequency in Hz
 */
uint32_t claw_test_probe_measure_hz(uint32_t window_ms);

#ifdef __cplusplus
}
#endif
