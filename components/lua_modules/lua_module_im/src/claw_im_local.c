/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Native Local/Web channel ownership and safe synchronous callback replacement.
#include "claw_im_local.h"
#include <stdlib.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

struct claw_im_local_t {
    claw_im_gateway_handle_t gateway;
    SemaphoreHandle_t mutex;
    claw_im_gateway_send_message_fn callback;
    void *callback_ctx;
    size_t active;
    bool started, drained, web_registered, local_registered, log_messages;
};
static void lock(claw_im_local_handle_t h)
{
    xSemaphoreTake(h->mutex, portMAX_DELAY);
}

static void unlock(claw_im_local_handle_t h)
{
    xSemaphoreGive(h->mutex);
}

static bool ready(void *ctx)
{
    claw_im_local_handle_t h = ctx;
    lock(h);
    bool available = h->started && h->callback;
    unlock(h);
    return available;
}

static esp_err_t send(const claw_im_gateway_message_t *message, void *ctx)
{
    claw_im_local_handle_t h = ctx;
    lock(h);
    if (!h->started || !h->callback) {
        unlock(h);
        return ESP_ERR_INVALID_STATE;
    }
    ++h->active;
    claw_im_gateway_send_message_fn callback = h->callback;
    void *callback_ctx = h->callback_ctx;
    unlock(h);
    esp_err_t err = claw_im_gateway_check_control(message->control);
    if (err == ESP_OK) {
        if (h->log_messages) {
            ESP_LOGI("im_local", "Outbound %s chat=%s text=%.80s", message->channel, message->chat_id,
                     message->message);
        }
        err = callback(message, callback_ctx);
    }
    lock(h);
    --h->active;
    unlock(h);
    return err;
}

esp_err_t claw_im_local_create(const claw_im_local_config_t *config, claw_im_local_handle_t *out)
{
    if (!config || !config->gateway || !out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_im_local_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->gateway = config->gateway;
    h->log_messages = config->log_messages;
    h->drained = true;
    h->mutex = xSemaphoreCreateMutex();
    if (!h->mutex) {
        free(h);
        return ESP_ERR_NO_MEM;
    }
    const claw_im_gateway_platform_ops_t ops = {.is_ready = ready, .send_message = send};
    claw_im_gateway_platform_config_t platform = {.channel = "web", .ops = &ops, .user_ctx = h};
    esp_err_t err = claw_im_gateway_register_platform(h->gateway, &platform);
    if (err != ESP_OK) {
        vSemaphoreDelete(h->mutex);
        free(h);
        return err;
    }
    h->web_registered = true;
    platform.channel = "local";
    err = claw_im_gateway_register_platform(h->gateway, &platform);
    if (err != ESP_OK) {
        // Host serializes registration; this new, disabled registration cannot have a lease.
        esp_err_t cleanup = claw_im_gateway_unregister_platform(h->gateway, "web");
        if (cleanup != ESP_OK) {
            *out = h;
            return cleanup;
        }
        vSemaphoreDelete(h->mutex);
        free(h);
        return err;
    }
    h->local_registered = true;
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_local_register_cb(claw_im_local_handle_t h, claw_im_gateway_send_message_fn callback, void *ctx)
{
    if (!h || (!callback && ctx)) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    bool same = h->callback == callback && h->callback_ctx == ctx;
    esp_err_t err = !same && h->active ? ESP_ERR_INVALID_STATE : ESP_OK;
    if (err == ESP_OK) {
        h->callback = callback;
        h->callback_ctx = ctx;
    }
    unlock(h);
    return err;
}

esp_err_t claw_im_local_start(claw_im_local_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    lock(h);
    if (h->started) {
        unlock(h);
        return ESP_OK;
    }
    if (!h->drained || !h->web_registered || !h->local_registered) {
        unlock(h);
        return ESP_ERR_INVALID_STATE;
    }
    h->started = true;
    h->drained = false;
    unlock(h);
    esp_err_t err = claw_im_gateway_set_platform_enabled(h->gateway, "web", true);
    if (err == ESP_OK) {
        err = claw_im_gateway_set_platform_enabled(h->gateway, "local", true);
    }
    if (err != ESP_OK) {
        (void)claw_im_local_stop(h, 0);
    }
    return err;
}

esp_err_t claw_im_local_stop(claw_im_local_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    const claw_im_gateway_control_t control = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    // The first drain also rejects self-stop before changing backend state.
    const char *first = h->web_registered ? "web" : h->local_registered ? "local" : NULL;
    esp_err_t err = first ? claw_im_gateway_drain_platform(h->gateway, first, 0) : ESP_OK;
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        return err;
    }
    lock(h);
    h->started = false;
    h->drained = false;
    unlock(h);
    if (h->local_registered) {
        err = claw_im_gateway_set_platform_enabled(h->gateway, "local", false);
        if (err != ESP_OK) {
            return err;
        }
    }
    err = h->web_registered
          ? claw_im_gateway_drain_platform(h->gateway, "web", claw_im_gateway_remaining_ms(&control, timeout_ms))
          : ESP_OK;
    if (err == ESP_OK && h->local_registered) {
        err = claw_im_gateway_drain_platform(h->gateway, "local", claw_im_gateway_remaining_ms(&control, timeout_ms));
    }
    if (err == ESP_OK) {
        lock(h);
        h->drained = true;
        unlock(h);
    }
    return err;
}

esp_err_t claw_im_local_delete(claw_im_local_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    lock(h);
    bool busy = h->started || !h->drained || h->active;
    unlock(h);
    if (busy) {
        return ESP_ERR_INVALID_STATE;
    }
    if (h->web_registered) {
        esp_err_t err = claw_im_gateway_unregister_platform(h->gateway, "web");
        if (err != ESP_OK) {
            return err;
        }
        h->web_registered = false;
    }
    if (h->local_registered) {
        esp_err_t err = claw_im_gateway_unregister_platform(h->gateway, "local");
        if (err != ESP_OK) {
            return err;
        }
        h->local_registered = false;
    }
    vSemaphoreDelete(h->mutex);
    free(h);
    return ESP_OK;
}
