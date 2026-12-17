/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct button_driver_t button_driver_t; /*!< Type of button object */

struct button_driver_t {
    bool enable_power_save; /*!< Optional power-save flag */
    uint8_t (*get_key_level)(button_driver_t *button_driver); /*!< Read normalized level (1=active, 0=inactive) */
    esp_err_t (*enter_power_save)(button_driver_t *button_driver); /*!< Optional enter power-save hook */
    esp_err_t (*exit_power_save)(button_driver_t *button_driver); /*!< Optional exit power-save hook */
    int32_t (*get_gpio_num)(button_driver_t *button_driver); /*!< Optional GPIO number hook */
    esp_err_t (*del)(button_driver_t *button_driver); /*!< Delete driver instance */
};

#ifdef __cplusplus
}
#endif
