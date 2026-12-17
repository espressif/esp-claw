/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "claw_button_backend.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"

#if defined(CONFIG_ESP_BOARD_DEV_BUTTON_SUPPORT) && __has_include("esp_board_manager_includes.h")
#include "esp_board_manager_includes.h"
#include "claw_hw_registry.h"
#define BTN_HAVE_BOARD_BUTTONS 1
#else
#define BTN_HAVE_BOARD_BUTTONS 0
#endif

void btn_spec_cleanup(btn_open_spec_t *spec)
{
    if (!spec) {
        return;
    }
    if (spec->kind == CLAW_BUTTON_KIND_MATRIX) {
        free(spec->u.matrix.rows);
        spec->u.matrix.rows = NULL;
        free(spec->u.matrix.cols);
        spec->u.matrix.cols = NULL;
        if (spec->u.matrix.labels) {
            for (size_t i = 0; i < spec->u.matrix.label_count; i++) {
                free(spec->u.matrix.labels[i]);
                spec->u.matrix.labels[i] = NULL;
            }
            free(spec->u.matrix.labels);
            spec->u.matrix.labels = NULL;
        }
        spec->u.matrix.label_count = 0;
    }
}

#if BTN_HAVE_BOARD_BUTTONS

static const esp_board_device_desc_t *find_board_button_desc(const char *query, int *out_sub_index)
{
    extern const esp_board_device_desc_t g_esp_board_devices[];
    *out_sub_index = -1;

    for (const esp_board_device_desc_t *desc = g_esp_board_devices; desc && desc->name; desc = desc->next) {
        if (!desc->type || strcmp(desc->type, ESP_BOARD_DEVICE_TYPE_BUTTON) != 0) {
            continue;
        }
        if (strcmp(desc->name, query) == 0) {
            return desc;
        }

        const dev_button_config_t *cfg = (const dev_button_config_t *)desc->cfg;
        if (cfg && cfg->sub_type && strcmp(cfg->sub_type, "adc_multi") == 0) {
            size_t n = cfg->sub_cfg.adc.multi.button_num;
            for (size_t i = 0; i < n; i++) {
                const char *lbl = cfg->sub_cfg.adc.multi.button_labels[i];
                char full_id[CLAW_BUTTON_ID_SIZE];
                if (lbl && lbl[0]) {
                    snprintf(full_id, sizeof(full_id), "%s.%s", desc->name, lbl);
                } else {
                    snprintf(full_id, sizeof(full_id), "%s.%u", desc->name, (unsigned)i);
                }
                if (strcmp(full_id, query) == 0) {
                    *out_sub_index = (int)i;
                    return desc;
                }
            }
        }
    }
    return NULL;
}

static void copy_dev_timing(btn_device_t *dev, const btn_open_spec_t *spec)
{
    dev->long_press_count = spec->long_press_count;
    for (size_t i = 0; i < spec->long_press_count; i++) {
        dev->long_press_ms[i] = spec->long_press_ms[i];
    }
    dev->short_press_ms = spec->short_press_ms ? spec->short_press_ms : CLAW_BUTTON_DEFAULT_SHORT_MS;
    dev->multi_click_count = spec->multi_click_count;
    for (size_t i = 0; i < spec->multi_click_count; i++) {
        dev->multi_clicks[i] = spec->multi_clicks[i];
    }
}

#endif /* BTN_HAVE_BOARD_BUTTONS */

size_t btn_backend_board_list(btn_board_desc_t *out, size_t max_items)
{
#if BTN_HAVE_BOARD_BUTTONS
    extern const esp_board_device_desc_t g_esp_board_devices[];
    size_t count = 0;

    for (const esp_board_device_desc_t *desc = g_esp_board_devices;
            desc && desc->name && count < max_items;
            desc = desc->next) {
        if (!desc->type || strcmp(desc->type, ESP_BOARD_DEVICE_TYPE_BUTTON) != 0) {
            continue;
        }
        const dev_button_config_t *cfg = (const dev_button_config_t *)desc->cfg;
        if (cfg && cfg->sub_type && strcmp(cfg->sub_type, "adc_multi") == 0) {
            size_t n = cfg->sub_cfg.adc.multi.button_num;
            for (size_t i = 0; i < n && count < max_items; i++) {
                const char *lbl = cfg->sub_cfg.adc.multi.button_labels[i];
                btn_board_desc_t *item = &out[count++];
                memset(item, 0, sizeof(*item));
                if (lbl && lbl[0]) {
                    snprintf(item->id, sizeof(item->id), "%s.%s", desc->name, lbl);
                    snprintf(item->name, sizeof(item->name), "%s", lbl);
                } else {
                    snprintf(item->id, sizeof(item->id), "%s.%u", desc->name, (unsigned)i);
                    snprintf(item->name, sizeof(item->name), "%s.%u", desc->name, (unsigned)i);
                }
                snprintf(item->group, sizeof(item->group), "%s", desc->name);
                snprintf(item->sub_type, sizeof(item->sub_type), "adc_multi");
            }
        } else {
            btn_board_desc_t *item = &out[count++];
            memset(item, 0, sizeof(*item));
            snprintf(item->id, sizeof(item->id), "%s", desc->name);
            snprintf(item->name, sizeof(item->name), "%s", desc->name);
            if (cfg && cfg->sub_type) {
                snprintf(item->sub_type, sizeof(item->sub_type), "%s", cfg->sub_type);
                if (strcmp(cfg->sub_type, "gpio") == 0) {
                    item->has_active_level = true;
                    item->active_level = cfg->sub_cfg.gpio.active_level;
                }
            } else {
                snprintf(item->sub_type, sizeof(item->sub_type), "board");
            }
        }
    }
    return count;
#else
    (void)out;
    (void)max_items;
    return 0;
#endif
}

esp_err_t btn_backend_board_open(lua_State *L, btn_context_t *ctx, const btn_open_spec_t *spec,
                                 btn_group_t **out_group, const char **out_err_code)
{
#if BTN_HAVE_BOARD_BUTTONS
    int sub_index = -1;
    const esp_board_device_desc_t *desc = find_board_button_desc(spec->u.board.device_name, &sub_index);
    if (!desc) {
        *out_err_code = "not_found";
        return ESP_ERR_NOT_FOUND;
    }

    char key[CLAW_HW_KEY_SIZE];
    const char *keys[] = { claw_hw_key_device(key, sizeof(key), desc->name) };
    if (!keys[0]) {
        *out_err_code = "invalid_argument";
        return ESP_ERR_INVALID_ARG;
    }

    claw_lua_hw_lease_t lease = { 0 };
    esp_err_t err = claw_lua_hw_claim(L, &lease, "lua/button", keys, 1);
    if (err != ESP_OK) {
        *out_err_code = (err == CLAW_HW_ERR_CONFLICT) ? "busy" : "unavailable";
        return err;
    }

    void *raw_handle = NULL;
    err = esp_board_manager_get_device_handle(desc->name, &raw_handle);
    if (err != ESP_OK || !raw_handle) {
        err = esp_board_manager_init_device_by_name(desc->name);
        if (err == ESP_OK) {
            err = esp_board_manager_get_device_handle(desc->name, &raw_handle);
        }
    }
    if (err != ESP_OK || !raw_handle) {
        (void)claw_lua_hw_release(&lease);
        *out_err_code = (err == CLAW_HW_ERR_CONFLICT) ? "busy" : "hardware_error";
        return err != ESP_OK ? err : ESP_ERR_INVALID_STATE;
    }

    dev_button_handles_t *handles = (dev_button_handles_t *)raw_handle;
    const dev_button_config_t *cfg = (const dev_button_config_t *)desc->cfg;
    if (handles->num_buttons == 0) {
        (void)claw_lua_hw_release(&lease);
        *out_err_code = "hardware_error";
        return ESP_ERR_INVALID_STATE;
    }

    size_t open_count = (sub_index >= 0) ? 1U : (size_t)handles->num_buttons;
    if (sub_index >= 0 && (uint8_t)sub_index >= handles->num_buttons) {
        (void)claw_lua_hw_release(&lease);
        *out_err_code = "not_found";
        return ESP_ERR_NOT_FOUND;
    }

    btn_group_t *group = NULL;
    err = btn_group_create(L, ctx, CLAW_BUTTON_KIND_BOARD, true, open_count, &group);
    if (err != ESP_OK) {
        (void)claw_lua_hw_release(&lease);
        *out_err_code = "no_memory";
        return err;
    }
    group->lease = lease;

    for (size_t i = 0; i < open_count; i++) {
        size_t hw_idx = (sub_index >= 0) ? (size_t)sub_index : i;
        btn_device_t *dev = &group->devices[i];
        dev->handle = handles->button_handles[hw_idx];
        copy_dev_timing(dev, spec);

        if (cfg && cfg->sub_type && strcmp(cfg->sub_type, "adc_multi") == 0) {
            const char *lbl = cfg->sub_cfg.adc.multi.button_labels[hw_idx];
            if (lbl && lbl[0]) {
                snprintf(dev->id, sizeof(dev->id), "%s.%s", desc->name, lbl);
                snprintf(dev->name, sizeof(dev->name), "%s", lbl);
            } else {
                snprintf(dev->id, sizeof(dev->id), "%s.%u", desc->name, (unsigned)hw_idx);
                snprintf(dev->name, sizeof(dev->name), "%s.%u", desc->name, (unsigned)hw_idx);
            }
            snprintf(dev->group_name, sizeof(dev->group_name), "%s", desc->name);
        } else {
            snprintf(dev->id, sizeof(dev->id), "%s", desc->name);
            snprintf(dev->name, sizeof(dev->name), "%s", desc->name);
            if (cfg && cfg->sub_type && strcmp(cfg->sub_type, "gpio") == 0) {
                dev->has_active_level = true;
                dev->active_level = cfg->sub_cfg.gpio.active_level;
            }
        }

        if (spec->long_press_count > 0 || spec->short_press_ms > 0) {
            (void)btn_device_set_timing(dev,
                                        spec->long_press_count > 0 ? spec->long_press_ms[0] : 0,
                                        spec->long_press_count > 0,
                                        spec->short_press_ms,
                                        spec->short_press_ms > 0);
        }
    }

    btn_group_attach(group);
    *out_group = group;
    return ESP_OK;
#else
    (void)L;
    (void)ctx;
    (void)spec;
    (void)out_group;
    *out_err_code = "not_found";
    return ESP_ERR_NOT_FOUND;
#endif
}
