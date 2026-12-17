/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Register the LED capability group.
 *
 * Bridges the board manager's led_strip device (which owns the GPIO/RMT
 * channel, so Lua cannot instantiate its own strip) to the agent and to
 * Lua via capability.call("led_set_color", {r=0,g=255,b=0}).
 * If the board has no led_strip device, registration still succeeds and
 * led_set_color reports ok=false.
 */
esp_err_t cap_led_register_group(void);

#ifdef __cplusplus
}
#endif
