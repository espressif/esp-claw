/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "button_types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*button_cb_t)(void *button_handle, void *usr_data);

typedef enum {
    BUTTON_PRESS_DOWN = 0,
    BUTTON_PRESS_UP,
    BUTTON_PRESS_REPEAT,
    BUTTON_PRESS_REPEAT_DONE,
    BUTTON_SINGLE_CLICK,
    BUTTON_DOUBLE_CLICK,
    BUTTON_MULTIPLE_CLICK,
    BUTTON_LONG_PRESS_START,
    BUTTON_LONG_PRESS_HOLD,
    BUTTON_LONG_PRESS_UP,
    BUTTON_PRESS_END,
    BUTTON_EVENT_MAX,
    BUTTON_NONE_PRESS,
} button_event_t;

typedef union {
    struct long_press_t {
        uint16_t press_time; /*!< Press time in ms for long press callbacks */
    } long_press;
    struct multiple_clicks_t {
        uint16_t clicks; /*!< Target click count for multiple_click */
    } multiple_clicks;
} button_event_args_t;

typedef enum {
    BUTTON_LONG_PRESS_TIME_MS = 0,
    BUTTON_SHORT_PRESS_TIME_MS,
    BUTTON_PARAM_MAX,
} button_param_t;

esp_err_t iot_button_delete(button_handle_t btn_handle);

esp_err_t iot_button_register_cb(button_handle_t btn_handle, button_event_t event,
                                 button_event_args_t *event_args, button_cb_t cb, void *usr_data);

esp_err_t iot_button_unregister_cb(button_handle_t btn_handle, button_event_t event,
                                   button_event_args_t *event_args);

button_event_t iot_button_get_event(button_handle_t btn_handle);

uint8_t iot_button_get_repeat(button_handle_t btn_handle);

uint32_t iot_button_get_pressed_time(button_handle_t btn_handle);

uint16_t iot_button_get_long_press_hold_cnt(button_handle_t btn_handle);

esp_err_t iot_button_set_param(button_handle_t btn_handle, button_param_t param, void *value);

uint8_t iot_button_get_key_level(button_handle_t btn_handle);

#ifdef __cplusplus
}
#endif
