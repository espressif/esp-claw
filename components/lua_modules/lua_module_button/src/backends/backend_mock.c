/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_button_backend.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include "button_interface.h"
#include "iot_button.h"

typedef struct {
    button_driver_t base;
    atomic_uchar level;
} mock_btn_driver_t;

typedef struct {
    mock_btn_driver_t *drv;
} mock_btn_priv_t;

static uint8_t mock_get_key_level(button_driver_t *driver)
{
    mock_btn_driver_t *mock = (mock_btn_driver_t *)driver;
    return atomic_load(&mock->level) ? BUTTON_ACTIVE : BUTTON_INACTIVE;
}

static esp_err_t mock_del(button_driver_t *driver)
{
    free(driver);
    return ESP_OK;
}

typedef struct {
    btn_device_t *dev;
    const btn_open_spec_t *spec;
    mock_btn_driver_t *drv;
} mock_create_args_t;

static esp_err_t mock_create_on_timer(void *arg)
{
    mock_create_args_t *req = arg;
    button_config_t btn_cfg = {
        .long_press_time = req->spec->long_press_count > 0 ? req->spec->long_press_ms[0] : 0,
        .short_press_time = req->spec->short_press_ms,
    };
    return iot_button_create(&btn_cfg, &req->drv->base, &req->dev->handle);
}

esp_err_t btn_backend_mock_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                btn_group_t **out_group, const char **out_err_code)
{
    btn_group_t *group = NULL;
    esp_err_t err = btn_group_create(L, ctx, CLAW_BUTTON_KIND_MOCK, false, 1, &group);
    if (err != ESP_OK) {
        *out_err_code = "no_memory";
        return err;
    }

    mock_btn_driver_t *drv = calloc(1, sizeof(*drv));
    mock_btn_priv_t *priv = calloc(1, sizeof(*priv));
    if (!drv || !priv) {
        free(priv);
        free(drv);
        free(group->devices);
        free(group);
        *out_err_code = "no_memory";
        return ESP_ERR_NO_MEM;
    }
    drv->base.get_key_level = mock_get_key_level;
    drv->base.del = mock_del;
    atomic_init(&drv->level, spec->u.mock.initial_active ? 1U : 0U);
    priv->drv = drv;

    btn_device_t *dev = &group->devices[0];
    mock_create_args_t req = {
        .dev = dev,
        .spec = spec,
        .drv = drv,
    };
    err = claw_lua_hw_timer_call(mock_create_on_timer, &req);
    if (err != ESP_OK || !dev->handle) {
        free(priv);
        free(drv);
        free(group->devices);
        free(group);
        *out_err_code = "hardware_error";
        return err != ESP_OK ? err : ESP_FAIL;
    }

    dev->backend_priv = priv;
    if (spec->name[0]) {
        snprintf(dev->id, sizeof(dev->id), "%s", spec->name);
        snprintf(dev->name, sizeof(dev->name), "%s", spec->name);
    } else {
        snprintf(dev->id, sizeof(dev->id), "mock");
        snprintf(dev->name, sizeof(dev->name), "mock");
    }
    dev->has_active_level = true;
    dev->active_level = 1;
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

esp_err_t btn_backend_mock_set_level(btn_device_t *dev, uint8_t active)
{
    if (!dev || !dev->group || dev->group->closed || dev->group->kind != CLAW_BUTTON_KIND_MOCK) {
        return ESP_ERR_INVALID_STATE;
    }
    mock_btn_priv_t *priv = dev->backend_priv;
    if (!priv || !priv->drv) {
        return ESP_ERR_INVALID_STATE;
    }
    atomic_store(&priv->drv->level, active ? 1U : 0U);
    return ESP_OK;
}
