/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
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

/* Matches both esp_board_periph_*_func and esp_board_device_*_func. */
typedef esp_err_t (*claw_hw_board_init_func_t)(void *config, int size, void **handle);
typedef esp_err_t (*claw_hw_board_deinit_func_t)(void *handle);

typedef struct {
    const char *name;
    bool device;
    size_t group; /* Codec/I2S aliases share one physical claim. */
    const claw_hw_board_resource_t *resources;
    size_t resource_count;
    bool board_owned;
    claw_hw_board_init_func_t init;     /* Generated per-entry hook forwarding to claw_hw_board_driver_init() */
    claw_hw_board_deinit_func_t deinit; /* Generated per-entry hook forwarding to claw_hw_board_driver_deinit() */
} claw_hw_board_group_t;

typedef struct {
    const claw_hw_board_group_t *groups;
    size_t group_count;
} claw_hw_board_config_t;

/* Generated from the selected board YAML at configure time. */
extern const claw_hw_board_config_t claw_hw_board_generated;

/* Ownership wrappers around the Board Manager driver ops of groups[index]. */
esp_err_t claw_hw_board_driver_init(size_t index, void *config, int size, void **handle);
esp_err_t claw_hw_board_driver_deinit(size_t index, void *handle);

/* Board Manager ops carry no name, so each entry gets its own forwarding pair. */
#define CLAW_HW_BOARD_DEFINE_HOOKS(index) \
    static esp_err_t claw_hw_board_init_##index(void *config, int size, void **handle) \
    { \
        return claw_hw_board_driver_init(index, config, size, handle); \
    } \
    static esp_err_t claw_hw_board_deinit_##index(void *handle) \
    { \
        return claw_hw_board_driver_deinit(index, handle); \
    }

#ifdef __cplusplus
}
#endif
