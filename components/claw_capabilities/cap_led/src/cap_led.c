/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-License-Identifier: Apache-2.0
 */

#include "cap_led.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "claw_cap.h"
#include "dev_led_strip.h"
#include "esp_board_manager.h"
#include "esp_log.h"
#include "led_strip.h"

static const char *TAG = "cap_led";

static led_strip_handle_t s_strip;
static const char *s_device_name;

static const char *const s_device_candidates[] = {
    "led_strip",
    "rgb_led",
    "led",
};

static esp_err_t cap_led_attach(void)
{
    for (size_t c = 0; c < sizeof(s_device_candidates) / sizeof(s_device_candidates[0]); c++) {
        void *handle = NULL;
        if (esp_board_manager_get_device_handle(s_device_candidates[c], &handle) != ESP_OK ||
            handle == NULL) {
            continue;
        }
        dev_led_strip_handles_t *handles = (dev_led_strip_handles_t *)handle;
        if (handles->strip_handle == NULL) {
            continue;
        }
        s_strip = handles->strip_handle;
        s_device_name = s_device_candidates[c];
        ESP_LOGI(TAG, "attached led_strip device=%s", s_device_name);
        return ESP_OK;
    }
    ESP_LOGW(TAG, "no led_strip device found on this board");
    return ESP_OK;
}

static int cap_led_json_int(const char *json, const char *key, int fallback)
{
    char pattern[16];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *pos = json ? strstr(json, pattern) : NULL;
    if (pos == NULL) {
        return fallback;
    }
    pos = strchr(pos + strlen(pattern), ':');
    if (pos == NULL) {
        return fallback;
    }
    return (int)strtol(pos + 1, NULL, 10);
}

static int cap_led_clamp(int value)
{
    return value < 0 ? 0 : (value > 255 ? 255 : value);
}

static esp_err_t cap_led_execute_set_color(const char *input_json,
                                           const claw_cap_call_context_t *ctx,
                                           char *output, size_t output_size)
{
    (void)ctx;
    if (s_strip == NULL) {
        snprintf(output, output_size,
                 "{\"ok\":false,\"error\":\"no led_strip device on this board\"}");
        return ESP_OK;
    }
    int r = cap_led_clamp(cap_led_json_int(input_json, "r", 0));
    int g = cap_led_clamp(cap_led_json_int(input_json, "g", 0));
    int b = cap_led_clamp(cap_led_json_int(input_json, "b", 0));
    int index = cap_led_json_int(input_json, "index", 0);
    if (index < 0) {
        index = 0;
    }
    esp_err_t err = led_strip_set_pixel(s_strip, (uint32_t)index,
                                        (uint32_t)r, (uint32_t)g, (uint32_t)b);
    if (err == ESP_OK) {
        err = led_strip_refresh(s_strip);
    }
    if (err != ESP_OK) {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"%s\"}",
                 esp_err_to_name(err));
        return ESP_OK;
    }
    ESP_LOGI(TAG, "led_set_color index=%d r=%d g=%d b=%d", index, r, g, b);
    snprintf(output, output_size,
             "{\"ok\":true,\"device\":\"%s\",\"index\":%d,\"r\":%d,\"g\":%d,\"b\":%d}",
             s_device_name, index, r, g, b);
    return ESP_OK;
}

static const claw_cap_descriptor_t s_led_descriptors[] = {
    {
        .id = "led_set_color",
        .name = "led_set_color",
        .family = "led",
        .description = "Set the board's RGB LED colour via the board-manager "
                       "led_strip device. Input {r,g,b} each 0-255, optional "
                       "index (default 0). From Lua: local capability = "
                       "require(\"capability\"); capability.call(\"led_set_color\", "
                       "{r=0,g=255,b=0}). Do not create a led_strip in Lua; the "
                       "board manager owns the GPIO/RMT channel.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{"
                             "\"r\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
                             "\"g\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
                             "\"b\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":255},"
                             "\"index\":{\"type\":\"integer\",\"minimum\":0}},"
                             "\"required\":[\"r\",\"g\",\"b\"]}",
        .execute = cap_led_execute_set_color,
    },
};

static const claw_cap_group_t s_led_group = {
    .group_id = "cap_led",
    .descriptors = s_led_descriptors,
    .descriptor_count = sizeof(s_led_descriptors) / sizeof(s_led_descriptors[0]),
};

esp_err_t cap_led_register_group(void)
{
    if (claw_cap_group_exists(s_led_group.group_id)) {
        return ESP_OK;
    }
    esp_err_t err = cap_led_attach();
    if (err != ESP_OK) {
        return err;
    }
    err = claw_cap_register_group(&s_led_group);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register group failed: %s", esp_err_to_name(err));
    }
    return err;
}
