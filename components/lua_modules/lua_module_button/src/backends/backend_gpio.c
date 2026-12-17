/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_button_backend.h"

#include <stdio.h>
#include <string.h>
#include "button_gpio.h"
#include "driver/gpio.h"
#include "iot_button.h"

typedef struct {
    button_handle_t *out_handle;
    const button_config_t *btn_cfg;
    const button_gpio_config_t *gpio_cfg;
} gpio_create_args_t;

static esp_err_t gpio_create_on_timer(void *arg)
{
    gpio_create_args_t *req = arg;
    return iot_button_new_gpio_device(req->btn_cfg, req->gpio_cfg, req->out_handle);
}

esp_err_t btn_backend_gpio_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                btn_group_t **out_group, const char **out_err_code)
{
    if (!GPIO_IS_VALID_GPIO(spec->u.gpio.gpio_num)) {
        *out_err_code = "invalid_argument";
        return ESP_ERR_INVALID_ARG;
    }

    btn_group_t *group = NULL;
    esp_err_t err = btn_group_create(L, ctx, CLAW_BUTTON_KIND_GPIO, false, 1, &group);
    if (err != ESP_OK) {
        *out_err_code = "no_memory";
        return err;
    }

    err = claw_lua_hw_claim_gpio(L, &group->lease, "lua/button", spec->u.gpio.gpio_num);
    if (err != ESP_OK) {
        *out_err_code = (err == CLAW_HW_ERR_CONFLICT) ? "busy" : "unavailable";
        btn_group_unref(group);
        return err;
    }

    button_config_t btn_cfg = {
        .long_press_time = spec->long_press_count > 0 ? spec->long_press_ms[0] : 0,
        .short_press_time = spec->short_press_ms,
    };
    button_gpio_config_t gpio_cfg = {
        .gpio_num = spec->u.gpio.gpio_num,
        .active_level = spec->u.gpio.active_level,
        .enable_power_save = spec->u.gpio.enable_power_save,
        .disable_pull = spec->u.gpio.disable_pull,
#if SOC_GPIO_SUPPORT_PIN_HYS_FILTER
        .hys_ctrl_mode = spec->u.gpio.hys_filter ? GPIO_HYS_SOFT_ENABLE : GPIO_HYS_SOFT_DISABLE,
#endif
    };

    btn_device_t *dev = &group->devices[0];
    gpio_create_args_t req = {
        .out_handle = &dev->handle,
        .btn_cfg = &btn_cfg,
        .gpio_cfg = &gpio_cfg,
    };
    err = claw_lua_hw_timer_call(gpio_create_on_timer, &req);
    if (err != ESP_OK || !dev->handle) {
        *out_err_code = "hardware_error";
        (void)btn_group_close(group);
        free(group->devices);
        free(group);
        return err != ESP_OK ? err : ESP_FAIL;
    }

    if (spec->name[0]) {
        snprintf(dev->id, sizeof(dev->id), "%s", spec->name);
        snprintf(dev->name, sizeof(dev->name), "%s", spec->name);
    } else {
        snprintf(dev->id, sizeof(dev->id), "gpio:%d", spec->u.gpio.gpio_num);
        snprintf(dev->name, sizeof(dev->name), "gpio:%d", spec->u.gpio.gpio_num);
    }
    dev->has_active_level = true;
    dev->active_level = spec->u.gpio.active_level;
    dev->long_press_count = spec->long_press_count;
    for (size_t i = 0; i < spec->long_press_count; i++) {
        dev->long_press_ms[i] = spec->long_press_ms[i];
    }
    dev->short_press_ms = spec->short_press_ms ? spec->short_press_ms : CLAW_BUTTON_DEFAULT_SHORT_MS;
    dev->multi_click_count = spec->multi_click_count;
    for (size_t i = 0; i < spec->multi_click_count; i++) {
        dev->multi_clicks[i] = spec->multi_clicks[i];
    }

    btn_group_attach(group);
    *out_group = group;
    return ESP_OK;
}
