/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "sdkconfig.h"
#if CONFIG_LLM_TRIAL_ENABLE
#include "mosaico_trial_service.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <sys/param.h>
#include "claw_task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "mosaico_trial.h"

#define TRIAL_STACK_BYTES 8192
#define TRIAL_PRIORITY 4
#define TRIAL_WIFI_POLL_MS 1500
#define TRIAL_ACTIVATE_MS 40000
#define TRIAL_REFRESH_MARGIN_MS 60000
#define TRIAL_BACKOFF_MIN_MS 15000
#define TRIAL_BACKOFF_MAX_MS 600000
#define TRIAL_STOP_POLL_MS 10

static const char *TAG = "mosaico_trial";

struct mosaico_trial_service_t {
    claw_llm_trial_callbacks_t callbacks;
    TaskHandle_t task;
    SemaphoreHandle_t lock;
    SemaphoreHandle_t activated;
    atomic_bool exited;
    // The lock serializes publication with pause, rollback and stop. HTTPS runs outside it.
    bool enabled, stopping, waiting;
    uint32_t generation;
    esp_err_t result;
    llm_settings_t settings;
    mosaico_trial_credentials_t current;
    int64_t refresh_at_ms, expires_at_ms;
};

static int64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static esp_err_t bind_credentials(mosaico_trial_service_handle_t h, const llm_settings_t *settings,
                                  const mosaico_trial_credentials_t *credentials)
{
    // Never copy the token through the settings record (its API key field is shorter).
    claw_agent_api_config_t api;
    llm_settings_to_api_config(settings, &api);
    api.base_url = credentials->base_url;
    api.api_key = credentials->token;
    api.auth_type = "bearer";
    return h->callbacks.publish(h->callbacks.ctx, settings, &api);
}

static void trial_worker(void *ctx)
{
    mosaico_trial_service_handle_t h = ctx;
    uint32_t backoff = TRIAL_BACKOFF_MIN_MS;
    for (;;) {
        xSemaphoreTake(h->lock, portMAX_DELAY);
        if (h->stopping) {
            xSemaphoreGive(h->lock);
            break;
        }
        uint32_t generation = h->generation;
        int64_t remaining = h->refresh_at_ms - now_ms();
        if (!h->enabled || remaining > 0) {
            TickType_t wait = h->enabled ? pdMS_TO_TICKS(MIN(remaining, TRIAL_BACKOFF_MAX_MS)) : portMAX_DELAY;
            xSemaphoreGive(h->lock);
            ulTaskNotifyTake(pdTRUE, wait);
            continue;
        }
        xSemaphoreGive(h->lock);

        mosaico_trial_credentials_t fresh = {0};
        bool online = h->callbacks.online(h->callbacks.ctx);
        esp_err_t err = online ? mosaico_trial_fetch(&fresh) : ESP_ERR_INVALID_STATE;
        xSemaphoreTake(h->lock, portMAX_DELAY);
        if (h->enabled && generation == h->generation) {
            if (err == ESP_OK) {
                err = bind_credentials(h, &h->settings, &fresh);
            }
            if (err == ESP_OK) {
                free(h->current.token);
                h->current.token = NULL;
                h->current = fresh;
                fresh.token = NULL;
                int64_t ttl = (int64_t)h->current.lifetime_s * 1000;
                h->expires_at_ms = now_ms() + ttl;
                h->refresh_at_ms = h->expires_at_ms - MIN(ttl / 2, TRIAL_REFRESH_MARGIN_MS);
                backoff = TRIAL_BACKOFF_MIN_MS;
                ESP_LOGI(TAG, "Device-chat credentials active");
            } else if (h->waiting) {
                // The settings transaction will restore the previous profile.
                h->enabled = false;
            } else if (!online) {
                h->refresh_at_ms = now_ms() + TRIAL_WIFI_POLL_MS;
            } else {
                ESP_LOGW(TAG, "Trial activation failed (%s), retrying in %lu s", esp_err_to_name(err),
                         (unsigned long)(backoff / 1000));
                h->refresh_at_ms = now_ms() + backoff;
                backoff = MIN(backoff * 2, TRIAL_BACKOFF_MAX_MS);
            }
            if (h->waiting) {
                h->result = err;
                h->waiting = false;
                xSemaphoreGive(h->activated);
            }
        }
        xSemaphoreGive(h->lock);
        free(fresh.token);
        fresh.token = NULL;
    }
    atomic_store(&h->exited, true);
    claw_task_delete(NULL);
}

esp_err_t mosaico_trial_service_create(const claw_llm_trial_callbacks_t *callbacks,
                                       mosaico_trial_service_handle_t *out)
{
    if (!callbacks || !callbacks->online || !callbacks->publish || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    mosaico_trial_service_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->callbacks = *callbacks;
    atomic_init(&h->exited, false);
    h->lock = xSemaphoreCreateMutex();
    h->activated = xSemaphoreCreateBinary();
    const claw_task_config_t worker = {
        .name = "llm_trial", .stack_size = TRIAL_STACK_BYTES, .priority = TRIAL_PRIORITY,
        .core_id = tskNO_AFFINITY, .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM,
    };
    if (!h->lock || !h->activated || claw_task_create(&worker, trial_worker, h, &h->task) != pdPASS) {
        if (h->lock) {
            vSemaphoreDelete(h->lock);
            h->lock = NULL;
        }
        if (h->activated) {
            vSemaphoreDelete(h->activated);
            h->activated = NULL;
        }
        free(h);
        h = NULL;
        return ESP_ERR_NO_MEM;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t mosaico_trial_service_enable(mosaico_trial_service_handle_t h, const llm_settings_t *settings, bool at_boot)
{
    if (!h || !settings) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    if (h->current.token && now_ms() < h->expires_at_ms) {
        esp_err_t err = bind_credentials(h, settings, &h->current);
        if (err == ESP_OK) {
            h->settings = *settings;
            h->enabled = true;
            xTaskNotifyGive(h->task);
        }
        xSemaphoreGive(h->lock);
        return err;
    }
    // A settings-only edit while boot authentication is pending keeps the existing retry loop.
    if (h->enabled) {
        h->settings = *settings;
        xSemaphoreGive(h->lock);
        return ESP_OK;
    }
    h->settings = *settings;
    h->enabled = true;
    ++h->generation;
    h->refresh_at_ms = 0;
    h->waiting = !at_boot;
    xSemaphoreTake(h->activated, 0);
    xTaskNotifyGive(h->task);
    xSemaphoreGive(h->lock);
    if (at_boot) {
        return ESP_OK;
    }

    // A live switch must not report success while the old provider still serves requests.
    xSemaphoreTake(h->activated, pdMS_TO_TICKS(TRIAL_ACTIVATE_MS));
    xSemaphoreTake(h->lock, portMAX_DELAY);
    if (h->waiting) {
        h->enabled = h->waiting = false;
        h->result = ESP_ERR_TIMEOUT;
    }
    esp_err_t err = h->result;
    xSemaphoreGive(h->lock);
    return err;
}

void mosaico_trial_service_pause(mosaico_trial_service_handle_t h)
{
    if (!h) {
        return;
    }
    xSemaphoreTake(h->lock, portMAX_DELAY);
    h->enabled = false;
    ++h->generation;
    xTaskNotifyGive(h->task);
    xSemaphoreGive(h->lock);
}

esp_err_t mosaico_trial_service_delete(mosaico_trial_service_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_OK;
    }
    int64_t deadline = now_ms() + timeout_ms;
    if (xSemaphoreTake(h->lock, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    if (!h->stopping) {
        h->enabled = false;
        h->stopping = true;
        xTaskNotifyGive(h->task);
    }
    xSemaphoreGive(h->lock);
    while (!atomic_load(&h->exited)) {
        if (now_ms() >= deadline) {
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(pdMS_TO_TICKS(TRIAL_STOP_POLL_MS));
    }
    vSemaphoreDelete(h->activated);
    h->activated = NULL;
    vSemaphoreDelete(h->lock);
    h->lock = NULL;
    free(h->current.token);
    h->current.token = NULL;
    free(h);
    h = NULL;
    return ESP_OK;
}
#endif
