/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "display_service.h"
#include "display_service_backlight.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

#if CONFIG_ESP_BOARD_DEV_LEDC_CTRL_SUPPORT && CONFIG_ESP_BOARD_PERIPH_LEDC_SUPPORT
#include "devices/dev_ledc_ctrl/dev_ledc_ctrl.h"
#include "driver/ledc.h"
#include "esp_board_device.h"
#include "esp_board_manager.h"
#include "esp_board_periph.h"
#include "periph_ledc.h"
#define DISPLAY_BACKLIGHT_LEDC_ENABLED 1
#else
#define DISPLAY_BACKLIGHT_LEDC_ENABLED 0
#endif

#define DISPLAY_BACKLIGHT_DEVICE_NAME "lcd_brightness"
#define DISPLAY_BACKLIGHT_DEFAULT_PCT 80U
#define DISPLAY_BACKLIGHT_MIN_PCT     1U
#define DISPLAY_BACKLIGHT_MAX_PCT     100U
#define DISPLAY_BACKLIGHT_LOCK_MS     500U

static const char *TAG = "display_bl";

typedef struct {
    bool initialized;
    bool supported;
#if DISPLAY_BACKLIGHT_LEDC_ENABLED
    bool device_owned;
    ledc_mode_t speed_mode;
    ledc_channel_t channel;
    uint32_t max_duty;
#endif
    uint8_t brightness;
} display_backlight_state_t;

static display_backlight_state_t *s_bl = NULL;
static SemaphoreHandle_t s_bl_lock = NULL;
static portMUX_TYPE s_bl_init_mux = portMUX_INITIALIZER_UNLOCKED;

static bool backlight_lock(void)
{
    if (!s_bl_lock) {
        SemaphoreHandle_t created = xSemaphoreCreateMutex();
        if (!created) {
            return false;
        }
        portENTER_CRITICAL(&s_bl_init_mux);
        if (!s_bl_lock) {
            s_bl_lock = created;
            created = NULL;
        }
        portEXIT_CRITICAL(&s_bl_init_mux);
        if (created) {
            vSemaphoreDelete(created);
        }
    }
    return xSemaphoreTake(s_bl_lock, pdMS_TO_TICKS(DISPLAY_BACKLIGHT_LOCK_MS)) == pdTRUE;
}

static void backlight_unlock(void)
{
    if (s_bl_lock) {
        xSemaphoreGive(s_bl_lock);
    }
}

static display_backlight_state_t *backlight_ensure_state_locked(void)
{
    if (!s_bl) {
        s_bl = calloc(1, sizeof(*s_bl));
        if (!s_bl) {
            ESP_LOGE(TAG, "allocate backlight state failed");
            return NULL;
        }
        s_bl->brightness = DISPLAY_BACKLIGHT_DEFAULT_PCT;
    }
    return s_bl;
}

#if DISPLAY_BACKLIGHT_LEDC_ENABLED
static esp_err_t apply_duty_locked(const display_backlight_state_t *bl, uint8_t percent)
{
    uint32_t duty = (uint32_t)(((uint64_t)percent * bl->max_duty) / DISPLAY_BACKLIGHT_MAX_PCT);
    esp_err_t err = ledc_set_duty(bl->speed_mode, bl->channel, duty);
    if (err == ESP_OK) {
        err = ledc_update_duty(bl->speed_mode, bl->channel);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "apply backlight duty failed: %s", esp_err_to_name(err));
    }
    return err;
}
#endif

void display_service_backlight_init(void)
{
    if (!backlight_lock()) {
        ESP_LOGE(TAG, "backlight lock failed during init");
        return;
    }
    display_backlight_state_t *bl = backlight_ensure_state_locked();
    if (!bl) {
        backlight_unlock();
        return;
    }
    if (bl->initialized) {
        backlight_unlock();
        return;
    }
    bl->initialized = true;
    bl->supported = false;

#if DISPLAY_BACKLIGHT_LEDC_ENABLED
    bl->device_owned = false;

    if (!esp_board_manager_check_name(DISPLAY_BACKLIGHT_DEVICE_NAME)) {
        backlight_unlock();
        return;
    }

    periph_ledc_handle_t *ledc_handle = NULL;
    dev_ledc_ctrl_config_t *device_cfg = NULL;
    periph_ledc_config_t *periph_cfg = NULL;
    bool owned = false;

    esp_err_t err = esp_board_manager_get_device_handle(DISPLAY_BACKLIGHT_DEVICE_NAME, (void **)&ledc_handle);
    if (err != ESP_OK || !ledc_handle) {
        err = esp_board_manager_init_device_by_name(DISPLAY_BACKLIGHT_DEVICE_NAME);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "init %s failed: %s", DISPLAY_BACKLIGHT_DEVICE_NAME, esp_err_to_name(err));
            backlight_unlock();
            return;
        }
        owned = true;
        err = esp_board_manager_get_device_handle(DISPLAY_BACKLIGHT_DEVICE_NAME, (void **)&ledc_handle);
    }
    if (err != ESP_OK || !ledc_handle) {
        ESP_LOGE(TAG, "get %s handle failed: %s", DISPLAY_BACKLIGHT_DEVICE_NAME, esp_err_to_name(err));
        goto fail;
    }
    err = esp_board_manager_get_device_config(DISPLAY_BACKLIGHT_DEVICE_NAME, (void **)&device_cfg);
    if (err != ESP_OK || !device_cfg || !device_cfg->ledc_name) {
        ESP_LOGE(TAG, "get %s config failed: %s", DISPLAY_BACKLIGHT_DEVICE_NAME, esp_err_to_name(err));
        goto fail;
    }
    err = esp_board_manager_get_periph_config(device_cfg->ledc_name, (void **)&periph_cfg);
    if (err != ESP_OK || !periph_cfg || periph_cfg->duty_resolution == 0 || periph_cfg->duty_resolution >= 31) {
        ESP_LOGE(TAG, "get %s periph config failed", DISPLAY_BACKLIGHT_DEVICE_NAME);
        goto fail;
    }

    bl->speed_mode = ledc_handle->speed_mode;
    bl->channel = ledc_handle->channel;
    bl->max_duty = (1U << (uint32_t)periph_cfg->duty_resolution) - 1U;
    bl->device_owned = owned;
    bl->supported = true;
    (void)apply_duty_locked(bl, bl->brightness);
    backlight_unlock();
    return;

fail:
    if (owned) {
        (void)esp_board_manager_deinit_device_by_name(DISPLAY_BACKLIGHT_DEVICE_NAME);
    }
#endif
    backlight_unlock();
}

void display_service_backlight_deinit(void)
{
    if (!backlight_lock()) {
        return;
    }
    if (s_bl) {
#if DISPLAY_BACKLIGHT_LEDC_ENABLED
        if (s_bl->device_owned) {
            esp_err_t err = esp_board_manager_deinit_device_by_name(DISPLAY_BACKLIGHT_DEVICE_NAME);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "deinit %s failed: %s", DISPLAY_BACKLIGHT_DEVICE_NAME, esp_err_to_name(err));
            }
        }
#endif
        free(s_bl);
        s_bl = NULL;
    }
    backlight_unlock();
}

esp_err_t display_service_get_backlight(display_service_backlight_info_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!backlight_lock()) {
        return ESP_ERR_TIMEOUT;
    }
    *out = (display_service_backlight_info_t) {
        0
    };
    if (s_bl) {
        out->supported = s_bl->supported;
        out->dimmable = s_bl->supported;
        out->brightness = s_bl->brightness;
    } else {
        out->brightness = DISPLAY_BACKLIGHT_DEFAULT_PCT;
    }
    backlight_unlock();
    return ESP_OK;
}

esp_err_t display_service_set_brightness(uint8_t percent)
{
    if (percent < DISPLAY_BACKLIGHT_MIN_PCT || percent > DISPLAY_BACKLIGHT_MAX_PCT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!backlight_lock()) {
        return ESP_ERR_TIMEOUT;
    }
    display_backlight_state_t *bl = backlight_ensure_state_locked();
    if (!bl) {
        backlight_unlock();
        return ESP_ERR_NO_MEM;
    }
    if (!bl->initialized) {
        // Defer hardware write until display_service_start() initializes the backlight device.
        bl->brightness = percent;
        backlight_unlock();
        return ESP_OK;
    }
    if (!bl->supported) {
        // Leave stored brightness unchanged when backlight hardware is unsupported.
        backlight_unlock();
        return ESP_ERR_NOT_SUPPORTED;
    }
#if DISPLAY_BACKLIGHT_LEDC_ENABLED
    esp_err_t err = apply_duty_locked(bl, percent);
    if (err == ESP_OK) {
        bl->brightness = percent;
    }
    backlight_unlock();
    return err;
#else
    backlight_unlock();
    return ESP_ERR_NOT_SUPPORTED;
#endif
}
