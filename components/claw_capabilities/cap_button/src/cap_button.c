/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cap_button.h"

#include <stdio.h>
#include <string.h>

#include "claw_cap.h"
#include "claw_event_publisher.h"
#include "dev_button.h"
#include "esp_board_manager.h"
#include "esp_log.h"
#include "iot_button.h"

static const char *TAG = "cap_button";

/* Board-manager device names probed, in order. Boards name their button
 * device in board_devices.yaml; adc_button_group is the esp_boards
 * convention for ADC ladder groups. */
static const char *const s_device_candidates[] = {
    "adc_button_group",
    "button_group",
    "buttons",
    "button",
};

#define CAP_BUTTON_MAX 16

typedef struct {
    const char *device_name;
    uint8_t index;
    const char *label;
} cap_button_ctx_t;

static cap_button_ctx_t s_ctx[CAP_BUTTON_MAX];
static uint8_t s_button_count;
static const char *s_device_name;

static const char *cap_button_event_name(button_event_t event)
{
    switch (event) {
    case BUTTON_PRESS_DOWN:      return "press_down";
    case BUTTON_PRESS_UP:        return "press_up";
    case BUTTON_SINGLE_CLICK:    return "single_click";
    case BUTTON_DOUBLE_CLICK:    return "double_click";
    case BUTTON_MULTIPLE_CLICK:  return "multiple_click";
    case BUTTON_LONG_PRESS_START: return "long_press_start";
    case BUTTON_LONG_PRESS_HOLD: return "long_press_hold";
    case BUTTON_LONG_PRESS_UP:   return "long_press_up";
    case BUTTON_PRESS_REPEAT:    return "press_repeat";
    case BUTTON_PRESS_REPEAT_DONE: return "press_repeat_done";
    case BUTTON_PRESS_END:       return "press_end";
    default:                     return "unknown";
    }
}

static void cap_button_cb(void *button_handle, void *usr_data)
{
    const cap_button_ctx_t *ctx = (const cap_button_ctx_t *)usr_data;
    button_event_t event = iot_button_get_event((button_handle_t)button_handle);
    const char *event_name = cap_button_event_name(event);
    char event_key[64];
    char payload[192];

    snprintf(event_key, sizeof(event_key), "%s:%s", ctx->label, event_name);
    snprintf(payload, sizeof(payload),
             "{\"device\":\"%s\",\"label\":\"%s\",\"event\":\"%s\",\"index\":%u}",
             ctx->device_name, ctx->label, event_name, ctx->index);
    ESP_LOGI(TAG, "button %s %s", ctx->label, event_name);
    esp_err_t err = claw_event_router_publish_trigger("cap_button", "button",
                                                      event_key, payload);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "publish %s failed: %s", event_key, esp_err_to_name(err));
    }
}

static esp_err_t cap_button_attach(void)
{
    static const button_event_t events[] = {
        BUTTON_PRESS_DOWN, BUTTON_PRESS_UP, BUTTON_SINGLE_CLICK,
        BUTTON_DOUBLE_CLICK, BUTTON_LONG_PRESS_START, BUTTON_LONG_PRESS_UP,
    };

    for (size_t c = 0; c < sizeof(s_device_candidates) / sizeof(s_device_candidates[0]); c++) {
        void *handle = NULL;
        if (esp_board_manager_get_device_handle(s_device_candidates[c], &handle) != ESP_OK ||
            handle == NULL) {
            continue;
        }
        dev_button_handles_t *handles = (dev_button_handles_t *)handle;
        dev_button_config_t *config = NULL;
        (void)esp_board_manager_get_device_config(s_device_candidates[c], (void **)&config);

        s_device_name = s_device_candidates[c];
        s_button_count = handles->num_buttons > CAP_BUTTON_MAX
                             ? CAP_BUTTON_MAX : handles->num_buttons;
        for (uint8_t i = 0; i < s_button_count; i++) {
            const char *label = NULL;
            if (config != NULL && config->sub_type != NULL &&
                strcmp(config->sub_type, "adc_multi") == 0 &&
                i < config->sub_cfg.adc.multi.button_num) {
                label = config->sub_cfg.adc.multi.button_labels[i];
            }
            s_ctx[i].device_name = s_device_name;
            s_ctx[i].index = i;
            s_ctx[i].label = label != NULL ? label : "BUTTON";
            for (size_t e = 0; e < sizeof(events) / sizeof(events[0]); e++) {
                esp_err_t err = iot_button_register_cb(handles->button_handles[i],
                                                       events[e], NULL,
                                                       cap_button_cb, &s_ctx[i]);
                if (err != ESP_OK) {
                    ESP_LOGW(TAG, "register cb %s/%s failed: %s", s_ctx[i].label,
                             cap_button_event_name(events[e]), esp_err_to_name(err));
                }
            }
            ESP_LOGI(TAG, "attached button %u label=%s device=%s",
                     i, s_ctx[i].label, s_device_name);
        }
        return ESP_OK;
    }

    ESP_LOGW(TAG, "no button device found on this board");
    return ESP_OK;
}

static esp_err_t cap_button_execute_list(const char *input_json,
                                         const claw_cap_call_context_t *ctx,
                                         char *output, size_t output_size)
{
    (void)input_json;
    (void)ctx;
    int written = snprintf(output, output_size,
                           "{\"ok\":true,\"device\":%s%s%s,\"buttons\":[",
                           s_device_name ? "\"" : "",
                           s_device_name ? s_device_name : "null",
                           s_device_name ? "\"" : "");
    for (uint8_t i = 0; i < s_button_count && written > 0 &&
                        (size_t)written < output_size; i++) {
        written += snprintf(output + written, output_size - written,
                            "%s{\"index\":%u,\"label\":\"%s\"}",
                            i ? "," : "", s_ctx[i].index, s_ctx[i].label);
    }
    if (written > 0 && (size_t)written < output_size) {
        snprintf(output + written, output_size - written, "]}");
    }
    return ESP_OK;
}

static const claw_cap_descriptor_t s_button_descriptors[] = {
    {
        .id = "button_list",
        .name = "button_list",
        .family = "button",
        .description = "List the board's physical buttons and their labels. "
                       "Button presses publish event-router triggers with "
                       "source_cap=cap_button, event_type=button and "
                       "event_key=<label>:<event> (e.g. VOLUME_UP:press_down). "
                       "Use router rules to react to presses; do not probe GPIOs.",
        .kind = CLAW_CAP_KIND_HYBRID,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM | CLAW_CAP_FLAG_EMITS_EVENTS,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{}}",
        .execute = cap_button_execute_list,
    },
};

static const claw_cap_group_t s_button_group = {
    .group_id = "cap_button",
    .descriptors = s_button_descriptors,
    .descriptor_count = sizeof(s_button_descriptors) / sizeof(s_button_descriptors[0]),
};

esp_err_t cap_button_register_group(void)
{
    if (claw_cap_group_exists(s_button_group.group_id)) {
        return ESP_OK;
    }
    esp_err_t err = cap_button_attach();
    if (err != ESP_OK) {
        return err;
    }
    err = claw_cap_register_group(&s_button_group);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register group failed: %s", esp_err_to_name(err));
    }
    return err;
}
