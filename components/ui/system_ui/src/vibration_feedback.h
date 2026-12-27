/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "esp_err.h"
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

esp_err_t system_ui_vibration_init(void);
void system_ui_vibration_deinit(void);
void system_ui_add_click_feedback(lv_obj_t *obj);

#ifdef __cplusplus
}
#endif
