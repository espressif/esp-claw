/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "vibration_feedback.h"
#include "system_ui.h"
#include "esp_board_manager.h"
#include "esp_board_manager_includes.h"

#if defined(CONFIG_ESP_BOARD_DEV_LEDC_CTRL_SUPPORT)

#include "esp_check.h"
#include "esp_log.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/timers.h"
#include <stdatomic.h>

#define TAG "ui_vibration"
#define SYSTEM_UI_VIBRATION_DEVICE_NAME "vibration_motor"
#define SYSTEM_UI_VIBRATION_PULSE_MS 25
#define SYSTEM_UI_VIBRATION_MIN_INTERVAL_MS 80
#define SYSTEM_UI_VIBRATION_ACTIVE_PERCENT 100

typedef struct {
    TimerHandle_t timer;
    TickType_t last_pulse_tick;
    bool ready;
    bool device_acquired;
    uint32_t active_duty;
    // Immutable while initialized; no board lookup in timer context.
    ledc_mode_t speed_mode;
    ledc_channel_t channel;
    atomic_int stop_error;
} system_ui_vibration_state_t;

// The UI's vibration instance owns its device reference and one-shot timer.
static system_ui_vibration_state_t s_vibration;

static TickType_t system_ui_vibration_ms_to_ticks(uint32_t ms)
{
    TickType_t ticks = pdMS_TO_TICKS(ms);

    return ticks > 0 ? ticks : 1;
}

static esp_err_t system_ui_vibration_set_enabled(bool enabled)
{
    if (!s_vibration.ready) {
        return ESP_ERR_INVALID_STATE;
    }

    // Match the ESP-IDF LEDC flow: set duty first, then update duty to apply it.
    esp_err_t err = ledc_set_duty(s_vibration.speed_mode, s_vibration.channel, enabled ? s_vibration.active_duty : 0);
    return err == ESP_OK ? ledc_update_duty(s_vibration.speed_mode, s_vibration.channel) : err;
}

static void system_ui_vibration_timer_cb(TimerHandle_t timer)
{
    (void)timer;

    esp_err_t err = system_ui_vibration_set_enabled(false);
    if (err != ESP_OK) {
        // Formatting and console forwarding can overflow the 2 KiB timer stack.
        // Report failures from the next ordinary UI callback instead.
        atomic_store(&s_vibration.stop_error, err);
    }
}

static void system_ui_vibration_click_event_cb(lv_event_t *event)
{
    if (lv_event_get_code(event) == LV_EVENT_CLICKED) {
        system_ui_click_feedback();
    }
}

esp_err_t system_ui_vibration_init(void)
{
    esp_err_t ret = ESP_OK;
    dev_ledc_ctrl_config_t *device_config = NULL;
    periph_ledc_config_t *periph_config = NULL;
    periph_ledc_handle_t *ledc_handle = NULL;

    if (s_vibration.timer != NULL) {
        return ESP_OK;
    }
    if (!esp_board_manager_check_name(SYSTEM_UI_VIBRATION_DEVICE_NAME)) {
        ESP_LOGI(TAG, "board manager device '%s' not found, skip vibration", SYSTEM_UI_VIBRATION_DEVICE_NAME);
        return ESP_OK;
    }

    ESP_GOTO_ON_ERROR(esp_board_manager_init_device_by_name(SYSTEM_UI_VIBRATION_DEVICE_NAME),
                      fail, TAG, "init vibration motor LEDC device failed");
    s_vibration.device_acquired = true;
    ESP_GOTO_ON_ERROR(esp_board_manager_get_device_handle(SYSTEM_UI_VIBRATION_DEVICE_NAME, (void **)&ledc_handle),
                      fail, TAG, "get vibration motor LEDC handle failed");
    ESP_GOTO_ON_ERROR(esp_board_manager_get_device_config(SYSTEM_UI_VIBRATION_DEVICE_NAME, (void **)&device_config),
                      fail, TAG, "get vibration motor LEDC config failed");
    ESP_GOTO_ON_FALSE(device_config != NULL && device_config->ledc_name != NULL,
                      ESP_ERR_INVALID_ARG, fail, TAG, "invalid vibration motor LEDC config");
    ESP_GOTO_ON_ERROR(esp_board_manager_get_periph_config(device_config->ledc_name, (void **)&periph_config),
                      fail, TAG, "get vibration motor LEDC peripheral config failed");
    ESP_GOTO_ON_FALSE(ledc_handle != NULL && periph_config != NULL && periph_config->duty_resolution < 31,
                      ESP_ERR_INVALID_ARG, fail, TAG, "invalid vibration motor LEDC peripheral config");

    s_vibration.active_duty = (SYSTEM_UI_VIBRATION_ACTIVE_PERCENT * ((1U << (uint32_t)periph_config->duty_resolution) - 1U)) / 100U;
    s_vibration.speed_mode = ledc_handle->speed_mode;
    s_vibration.channel = ledc_handle->channel;
    atomic_store(&s_vibration.stop_error, ESP_OK);
    s_vibration.ready = true;
    ESP_GOTO_ON_ERROR(system_ui_vibration_set_enabled(false), fail, TAG, "disable vibration motor failed");

    s_vibration.timer = xTimerCreate("ui_vibration", system_ui_vibration_ms_to_ticks(SYSTEM_UI_VIBRATION_PULSE_MS), pdFALSE, NULL, system_ui_vibration_timer_cb);
    if (s_vibration.timer == NULL) {
        ESP_LOGE(TAG, "create vibration timer failed");
        ret = ESP_ERR_NO_MEM;
        goto fail;
    }
    s_vibration.last_pulse_tick = 0;
    ESP_LOGI(TAG, "vibration motor enabled: %s", SYSTEM_UI_VIBRATION_DEVICE_NAME);
    return ESP_OK;

fail:
    s_vibration.ready = false;
    s_vibration.active_duty = 0;
    if (s_vibration.device_acquired) {
        esp_err_t deinit_err = esp_board_manager_deinit_device_by_name(SYSTEM_UI_VIBRATION_DEVICE_NAME);
        if (deinit_err != ESP_OK) {
            ESP_LOGE(TAG, "release vibration motor after init failure failed: %s", esp_err_to_name(deinit_err));
        }
        s_vibration.device_acquired = false;
    }
    return ret;
}

void system_ui_vibration_deinit(void)
{
    if (s_vibration.timer != NULL) {
        (void)xTimerStop(s_vibration.timer, portMAX_DELAY);
        (void)xTimerDelete(s_vibration.timer, portMAX_DELAY);
        s_vibration.timer = NULL;
    }

    if (s_vibration.ready) {
        esp_err_t err = system_ui_vibration_set_enabled(false);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "disable vibration motor during deinit failed: %s", esp_err_to_name(err));
        }
    }
    if (s_vibration.device_acquired) {
        esp_err_t err = esp_board_manager_deinit_device_by_name(SYSTEM_UI_VIBRATION_DEVICE_NAME);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "release vibration motor failed: %s", esp_err_to_name(err));
        }
        s_vibration.device_acquired = false;
    }
    s_vibration.ready = false;
    s_vibration.active_duty = 0;
    s_vibration.last_pulse_tick = 0;
}

void system_ui_click_feedback(void)
{
    TickType_t now = xTaskGetTickCount();
    TickType_t min_interval = system_ui_vibration_ms_to_ticks(SYSTEM_UI_VIBRATION_MIN_INTERVAL_MS);

    if (s_vibration.timer == NULL) {
        return;
    }
    esp_err_t stop_err = atomic_exchange(&s_vibration.stop_error, ESP_OK);
    if (stop_err != ESP_OK) {
        ESP_LOGE(TAG, "stop vibration motor failed: %s", esp_err_to_name(stop_err));
    }
    if (s_vibration.last_pulse_tick != 0 && now - s_vibration.last_pulse_tick < min_interval) {
        return;
    }
    s_vibration.last_pulse_tick = now;

    // Keep the motor active only until the one-shot timer switches it off.
    esp_err_t err = system_ui_vibration_set_enabled(true);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "start vibration motor failed: %s", esp_err_to_name(err));
        return;
    }
    (void)xTimerStop(s_vibration.timer, 0);
    if (xTimerChangePeriod(s_vibration.timer, system_ui_vibration_ms_to_ticks(SYSTEM_UI_VIBRATION_PULSE_MS), 0) != pdPASS) {
        ESP_LOGE(TAG, "start vibration timer failed");
        (void)system_ui_vibration_set_enabled(false);
    }
}

void system_ui_add_click_feedback(lv_obj_t *obj)
{
    if (obj == NULL) {
        return;
    }

    lv_obj_add_event_cb(obj, system_ui_vibration_click_event_cb, LV_EVENT_CLICKED, NULL);
}

#else

esp_err_t system_ui_vibration_init(void)
{
    return ESP_OK;
}

void system_ui_vibration_deinit(void)
{
}

void system_ui_click_feedback(void)
{
}

void system_ui_add_click_feedback(lv_obj_t *obj)
{
    (void)obj;
}

#endif
