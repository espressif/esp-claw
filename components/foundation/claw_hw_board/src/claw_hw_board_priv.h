/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include "claw_hw_registry.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLAW_HW_BOARD_GPIO,
    CLAW_HW_BOARD_I2C_BUS,
    CLAW_HW_BOARD_I2C_ADDR,
    CLAW_HW_BOARD_I2S_BUS,
    CLAW_HW_BOARD_SPI_BUS,
    CLAW_HW_BOARD_UART_BUS,
    CLAW_HW_BOARD_ADC_UNIT,
    CLAW_HW_BOARD_ADC_CHANNEL,
    CLAW_HW_BOARD_LEDC_TIMER,
    CLAW_HW_BOARD_LEDC_CHANNEL,
    CLAW_HW_BOARD_SDMMC_SLOT,
    CLAW_HW_BOARD_DSI_BUS,
    CLAW_HW_BOARD_LDO_CHANNEL,
} claw_hw_board_resource_kind_t;

typedef struct {
    claw_hw_board_resource_kind_t kind;
    int a;
    int b; /* Address/channel/timer, SDMMC bus width, or zero. */
} claw_hw_board_resource_t;

typedef struct {
    const char *name;
    bool device;
    size_t group; /* Codec/I2S aliases share one physical claim. */
    const claw_hw_board_resource_t *resources;
    size_t resource_count;
    bool board_owned;
} claw_hw_board_group_t;

typedef struct {
    const claw_hw_board_group_t *groups;
    size_t group_count;
} claw_hw_board_config_t;

/* Generated from the selected board YAML at configure time. */
extern const claw_hw_board_config_t claw_hw_board_generated;

/* Lifecycle hooks called by the build-local Board Manager driver copies. */
esp_err_t claw_hw_board_driver_init(const char *name, bool device, esp_err_t (*init)(void *, int, void **), void *config,
                                    int size, void **handle);
esp_err_t claw_hw_board_driver_deinit(const char *name, bool device, esp_err_t (*deinit)(void *), void *handle);

#ifdef __cplusplus
}
#endif
