/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <string.h>

#include "esp_board_manager_includes.h"
#include "esp_check.h"
#include "esp_log.h"
#include "llm_settings.h"
#include "sdkconfig.h"

#if CONFIG_LLM_TRIAL_ENABLE
#include "mosaico_trial_service.h"

#define TRIAL_DEINIT_TIMEOUT_MS 5000

static const char *TAG = "mosaico_trial_dev";

typedef struct {
    mosaico_trial_service_handle_t service;
} trial_device_ctx_t;

static trial_device_ctx_t s_ctx;
#endif

static claw_llm_trial_provider_t s_provider;

#if CONFIG_LLM_TRIAL_ENABLE
static esp_err_t device_enable(void *ctx, const claw_llm_trial_callbacks_t *callbacks,
                               const llm_settings_t *settings, bool at_boot)
{
    trial_device_ctx_t *dev = ctx;
    ESP_RETURN_ON_FALSE(dev != NULL && callbacks != NULL && settings != NULL,
                        ESP_ERR_INVALID_ARG, TAG, "Invalid trial provider arguments");
    if (!dev->service) {
        ESP_RETURN_ON_ERROR(mosaico_trial_service_create(callbacks, &dev->service),
                            TAG, "Create Trial service failed");
    }
    return mosaico_trial_service_enable(dev->service, settings, at_boot);
}

static void device_pause(void *ctx)
{
    trial_device_ctx_t *dev = ctx;
    if (dev && dev->service) {
        mosaico_trial_service_pause(dev->service);
    }
}

static esp_err_t device_stop(void *ctx, uint32_t timeout_ms)
{
    trial_device_ctx_t *dev = ctx;
    if (!dev || !dev->service) {
        return ESP_OK;
    }
    esp_err_t err = mosaico_trial_service_delete(dev->service, timeout_ms);
    if (err == ESP_OK) {
        dev->service = NULL;
    }
    return err;
}
#endif

static int trial_device_init(void *config, int cfg_size, void **device_handle)
{
    (void)config;
    (void)cfg_size;
    memset(&s_provider, 0, sizeof(s_provider));
    *device_handle = &s_provider;
#if CONFIG_LLM_TRIAL_ENABLE
    memset(&s_ctx, 0, sizeof(s_ctx));
    s_provider = (claw_llm_trial_provider_t) {
        .enable = device_enable,
        .pause = device_pause,
        .stop = device_stop,
        .ctx = &s_ctx,
    };
#endif
    return ESP_OK;
}

static int trial_device_deinit(void *device_handle)
{
    claw_llm_trial_provider_t *provider = device_handle;
    if (!provider) {
        return ESP_OK;
    }
#if CONFIG_LLM_TRIAL_ENABLE
    trial_device_ctx_t *dev = provider->ctx;
    if (dev && dev->service) {
        esp_err_t err = mosaico_trial_service_delete(dev->service, TRIAL_DEINIT_TIMEOUT_MS);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Stop Trial service failed: %s", esp_err_to_name(err));
            return err;
        }
        dev->service = NULL;
    }
    memset(&s_ctx, 0, sizeof(s_ctx));
#endif
    memset(provider, 0, sizeof(*provider));
    return ESP_OK;
}

CUSTOM_DEVICE_IMPLEMENT(llm_trial, trial_device_init, trial_device_deinit);
