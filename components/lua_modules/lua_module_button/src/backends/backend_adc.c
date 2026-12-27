/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_button_backend.h"

#include <stdio.h>
#include <string.h>
#include "button_adc.h"
#include "esp_adc/adc_oneshot.h"
#include "iot_button.h"
#include "soc/soc_caps.h"

typedef struct {
    btn_group_t *group;
    const btn_open_spec_t *spec;
    adc_unit_t unit_id;
} adc_create_args_t;

static esp_err_t adc_create_on_timer(void *arg)
{
    adc_create_args_t *req = arg;
    const btn_open_spec_t *spec = req->spec;
    button_config_t btn_cfg = {
        .long_press_time = spec->long_press_count > 0 ? spec->long_press_ms[0] : 0,
        .short_press_time = spec->short_press_ms,
    };

    for (size_t i = 0; i < spec->u.adc.count; i++) {
        button_adc_config_t adc_cfg = {
            .adc_handle = NULL,
            .unit_id = req->unit_id,
            .adc_channel = (uint8_t)spec->u.adc.channel,
            .button_index = (uint8_t)i,
            .min = spec->u.adc.items[i].min_mv,
            .max = spec->u.adc.items[i].max_mv,
        };
        esp_err_t err = iot_button_new_adc_device(&btn_cfg, &adc_cfg, &req->group->devices[i].handle);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

esp_err_t btn_backend_adc_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                               btn_group_t **out_group, const char **out_err_code)
{
    if (spec->u.adc.unit < 1 || spec->u.adc.unit > SOC_ADC_PERIPH_NUM) {
        *out_err_code = "invalid_argument";
        return ESP_ERR_INVALID_ARG;
    }
    adc_unit_t unit_id = (adc_unit_t)(spec->u.adc.unit - 1);
    int channel = spec->u.adc.channel;
    if (channel < 0 || spec->u.adc.count == 0 || spec->u.adc.count > CONFIG_ADC_BUTTON_MAX_BUTTON_PER_CHANNEL) {
        *out_err_code = "invalid_argument";
        return ESP_ERR_INVALID_ARG;
    }

    int io_num = -1;
    if (adc_oneshot_channel_to_io(unit_id, (adc_channel_t)channel, &io_num) != ESP_OK) {
        *out_err_code = "invalid_argument";
        return ESP_ERR_INVALID_ARG;
    }

    btn_group_t *group = NULL;
    esp_err_t err = btn_group_create(L, ctx, CLAW_BUTTON_KIND_ADC, false, spec->u.adc.count, &group);
    if (err != ESP_OK) {
        *out_err_code = "no_memory";
        return err;
    }

    char keys_buf[3][CLAW_HW_KEY_SIZE];
    const char *keys[3] = {
        claw_hw_key_adc_unit(keys_buf[0], sizeof(keys_buf[0]), (int)unit_id),
        claw_hw_key_adc_channel(keys_buf[1], sizeof(keys_buf[1]), (int)unit_id, channel),
        claw_hw_key_gpio(keys_buf[2], sizeof(keys_buf[2]), io_num),
    };
    if (!keys[0] || !keys[1] || !keys[2]) {
        *out_err_code = "invalid_argument";
        free(group->devices);
        free(group);
        return ESP_ERR_INVALID_ARG;
    }

    err = claw_lua_hw_claim(L, &group->lease, "lua/button", keys, 3);
    if (err != ESP_OK) {
        *out_err_code = (err == CLAW_HW_ERR_CONFLICT) ? "busy" : "unavailable";
        free(group->devices);
        free(group);
        return err;
    }

    adc_create_args_t req = {
        .group = group,
        .spec = spec,
        .unit_id = unit_id,
    };
    err = claw_lua_hw_timer_call(adc_create_on_timer, &req);
    if (err != ESP_OK) {
        *out_err_code = "hardware_error";
        (void)btn_group_close(group);
        free(group->devices);
        free(group);
        return err;
    }

    char grp_name[CLAW_BUTTON_GROUP_SIZE];
    if (spec->name[0]) {
        snprintf(grp_name, sizeof(grp_name), "%s", spec->name);
    } else {
        snprintf(grp_name, sizeof(grp_name), "adc:%d:%d", spec->u.adc.unit, channel);
    }

    for (size_t i = 0; i < spec->u.adc.count; i++) {
        btn_device_t *dev = &group->devices[i];
        const char *lbl = spec->u.adc.items[i].name;
        snprintf(dev->group_name, sizeof(dev->group_name), "%s", grp_name);
        snprintf(dev->name, sizeof(dev->name), "%s", lbl);
        if (spec->u.adc.count == 1 && !spec->name[0]) {
            snprintf(dev->id, sizeof(dev->id), "%s", lbl);
        } else {
            snprintf(dev->id, sizeof(dev->id), "%.23s.%.23s", grp_name, lbl);
        }
        dev->long_press_count = spec->long_press_count;
        for (size_t t = 0; t < spec->long_press_count; t++) {
            dev->long_press_ms[t] = spec->long_press_ms[t];
        }
        dev->short_press_ms = spec->short_press_ms ? spec->short_press_ms : CLAW_BUTTON_DEFAULT_SHORT_MS;
        dev->multi_click_count = spec->multi_click_count;
        for (size_t c = 0; c < spec->multi_click_count; c++) {
            dev->multi_clicks[c] = spec->multi_clicks[c];
        }
    }

    btn_group_attach(group);
    *out_group = group;
    return ESP_OK;
}
