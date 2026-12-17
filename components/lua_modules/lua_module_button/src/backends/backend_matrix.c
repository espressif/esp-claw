/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_button_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "button_matrix.h"
#include "driver/gpio.h"
#include "iot_button.h"

typedef struct {
    btn_group_t *group;
    const btn_open_spec_t *spec;
    button_handle_t *handles;
    size_t count;
} matrix_create_args_t;

static esp_err_t matrix_create_on_timer(void *arg)
{
    matrix_create_args_t *req = arg;
    const btn_open_spec_t *spec = req->spec;
    button_config_t btn_cfg = {
        .long_press_time = spec->long_press_count > 0 ? spec->long_press_ms[0] : 0,
        .short_press_time = spec->short_press_ms,
    };
    button_matrix_config_t matrix_cfg = {
        .row_gpios = spec->u.matrix.rows,
        .col_gpios = spec->u.matrix.cols,
        .row_gpio_num = (uint32_t)spec->u.matrix.row_count,
        .col_gpio_num = (uint32_t)spec->u.matrix.col_count,
    };
    size_t size = req->count;
    esp_err_t err = iot_button_new_matrix_device(&btn_cfg, &matrix_cfg, req->handles, &size);
    if (err == ESP_OK) {
        for (size_t i = 0; i < req->count; i++) {
            req->group->devices[i].handle = req->handles[i];
        }
    }
    return err;
}

esp_err_t btn_backend_matrix_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                  btn_group_t **out_group, const char **out_err_code)
{
    size_t rcnt = spec->u.matrix.row_count;
    size_t ccnt = spec->u.matrix.col_count;
    if (rcnt == 0 || ccnt == 0 || rcnt > SIZE_MAX / ccnt) {
        *out_err_code = "invalid_argument";
        return ESP_ERR_INVALID_ARG;
    }
    size_t total = rcnt * ccnt;
    if (total > CONFIG_LUA_MODULE_BUTTON_MAX_KEYS_PER_VM) {
        *out_err_code = "no_memory";
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < rcnt; i++) {
        if (!GPIO_IS_VALID_OUTPUT_GPIO(spec->u.matrix.rows[i])) {
            *out_err_code = "invalid_argument";
            return ESP_ERR_INVALID_ARG;
        }
    }
    for (size_t i = 0; i < ccnt; i++) {
        if (!GPIO_IS_VALID_GPIO(spec->u.matrix.cols[i])) {
            *out_err_code = "invalid_argument";
            return ESP_ERR_INVALID_ARG;
        }
    }

    size_t gpio_total = rcnt + ccnt;
    char (*key_bufs)[CLAW_HW_KEY_SIZE] = calloc(gpio_total, CLAW_HW_KEY_SIZE);
    const char **keys = calloc(gpio_total, sizeof(char *));
    button_handle_t *handles = calloc(total, sizeof(button_handle_t));
    if (!key_bufs || !keys || !handles) {
        free(key_bufs);
        free(keys);
        free(handles);
        *out_err_code = "no_memory";
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < rcnt; i++) {
        keys[i] = claw_hw_key_gpio(key_bufs[i], CLAW_HW_KEY_SIZE, (int)spec->u.matrix.rows[i]);
    }
    for (size_t i = 0; i < ccnt; i++) {
        keys[rcnt + i] = claw_hw_key_gpio(key_bufs[rcnt + i], CLAW_HW_KEY_SIZE, (int)spec->u.matrix.cols[i]);
    }

    btn_group_t *group = NULL;
    esp_err_t err = btn_group_create(L, ctx, CLAW_BUTTON_KIND_MATRIX, false, total, &group);
    if (err != ESP_OK) {
        free(key_bufs);
        free(keys);
        free(handles);
        *out_err_code = "no_memory";
        return err;
    }

    err = claw_lua_hw_claim(L, &group->lease, "lua/button", keys, gpio_total);
    free(key_bufs);
    free(keys);
    if (err != ESP_OK) {
        free(handles);
        free(group->devices);
        free(group);
        *out_err_code = (err == CLAW_HW_ERR_CONFLICT) ? "busy" : "unavailable";
        return err;
    }

    matrix_create_args_t req = {
        .group = group,
        .spec = spec,
        .handles = handles,
        .count = total,
    };
    err = claw_lua_hw_timer_call(matrix_create_on_timer, &req);
    free(handles);
    if (err != ESP_OK) {
        (void)btn_group_close(group);
        free(group->devices);
        free(group);
        *out_err_code = "hardware_error";
        return err;
    }

    const char *grp_name = spec->name[0] ? spec->name : "matrix";
    for (size_t i = 0; i < total; i++) {
        btn_device_t *dev = &group->devices[i];
        snprintf(dev->group_name, sizeof(dev->group_name), "%s", grp_name);
        if (spec->u.matrix.labels && i < spec->u.matrix.label_count && spec->u.matrix.labels[i]) {
            snprintf(dev->name, sizeof(dev->name), "%s", spec->u.matrix.labels[i]);
            snprintf(dev->id, sizeof(dev->id), "%.23s.%.23s", grp_name, spec->u.matrix.labels[i]);
        } else {
            size_t r = i / ccnt;
            size_t c = i % ccnt;
            snprintf(dev->name, sizeof(dev->name), "r%uc%u", (unsigned)r, (unsigned)c);
            snprintf(dev->id, sizeof(dev->id), "%.23s.r%uc%u", grp_name, (unsigned)r, (unsigned)c);
        }
        dev->long_press_count = spec->long_press_count;
        for (size_t t = 0; t < spec->long_press_count; t++) {
            dev->long_press_ms[t] = spec->long_press_ms[t];
        }
        dev->short_press_ms = spec->short_press_ms ? spec->short_press_ms : CLAW_BUTTON_DEFAULT_SHORT_MS;
        dev->multi_click_count = spec->multi_click_count;
        for (size_t m = 0; m < spec->multi_click_count; m++) {
            dev->multi_clicks[m] = spec->multi_clicks[m];
        }
    }

    btn_group_attach(group);
    *out_group = group;
    return ESP_OK;
}
