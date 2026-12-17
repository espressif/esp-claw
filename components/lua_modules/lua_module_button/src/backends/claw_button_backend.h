/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "lua.h"
#include "button_core.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLAW_BUTTON_ADC_MAX_PER_CHAN 10

typedef struct {
    char name[CLAW_BUTTON_NAME_SIZE];
    uint16_t min_mv;
    uint16_t max_mv;
} btn_adc_item_spec_t;

typedef struct {
    claw_button_kind_t kind;
    char name[CLAW_BUTTON_NAME_SIZE];
    uint16_t long_press_ms[CLAW_BUTTON_MAX_TIERS];
    size_t long_press_count;
    uint16_t short_press_ms;
    uint16_t multi_clicks[CLAW_BUTTON_MAX_CLICKS];
    size_t multi_click_count;
    union {
        struct {
            char device_name[CLAW_BUTTON_ID_SIZE];
        } board;
        struct {
            int gpio_num;
            uint8_t active_level;
            bool disable_pull;
            bool enable_power_save;
            bool hys_filter;
        } gpio;
        struct {
            int unit;
            int channel;
            btn_adc_item_spec_t items[CLAW_BUTTON_ADC_MAX_PER_CHAN];
            size_t count;
        } adc;
        struct {
            int32_t *rows;
            size_t row_count;
            int32_t *cols;
            size_t col_count;
            char **labels;
            size_t label_count;
        } matrix;
        struct {
            uint8_t initial_active;
        } mock;
    } u;
} btn_open_spec_t;

typedef struct {
    char id[CLAW_BUTTON_ID_SIZE];
    char name[CLAW_BUTTON_NAME_SIZE];
    char group[CLAW_BUTTON_GROUP_SIZE];
    char sub_type[16];
    uint8_t active_level;
    bool has_active_level;
} btn_board_desc_t;

void btn_spec_cleanup(btn_open_spec_t *spec);

size_t btn_backend_board_list(btn_board_desc_t *out, size_t max_items);

esp_err_t btn_backend_board_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                 btn_group_t **out_group, const char **out_err_code);

esp_err_t btn_backend_gpio_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                btn_group_t **out_group, const char **out_err_code);

esp_err_t btn_backend_adc_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                               btn_group_t **out_group, const char **out_err_code);

esp_err_t btn_backend_matrix_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                  btn_group_t **out_group, const char **out_err_code);

#if CONFIG_LUA_MODULE_BUTTON_ENABLE_MOCK
esp_err_t btn_backend_mock_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                btn_group_t **out_group, const char **out_err_code);

esp_err_t btn_backend_mock_set_level(btn_device_t *dev, uint8_t active);
#endif

#ifdef __cplusplus
}
#endif
