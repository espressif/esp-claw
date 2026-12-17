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
 * Register the button capability group.
 *
 * Looks up the board's button device (board manager) and publishes button
 * events to the event router as triggers:
 *   source_cap = "cap_button", event_type = "button",
 *   event_key  = "<label>:<event>"   e.g. "VOLUME_UP:press_down"
 *   payload    = {"device":"adc_button_group","label":"VOLUME_UP",
 *                 "event":"press_down","index":3}
 *
 * Events are rules-only by default: they fire router rules and never invoke
 * the agent unless a rule routes them there. If the board has no button
 * device, registration still succeeds and button_list reports none.
 */
esp_err_t cap_button_register_group(void);

#ifdef __cplusplus
}
#endif
