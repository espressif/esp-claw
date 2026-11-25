/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Telegram lifecycle: cooperative worker shutdown and Gateway leases protect all borrowed state.
#include "tg_internal.h"
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static bool stopped(void *ctx)
{
    tg_control_t *control = ctx;
    return atomic_load(&control->owner->stop) || (control->parent && control->parent->stop_requested &&
                                                  control->parent->stop_requested(control->parent->ctx));
}

void tg_control_init(tg_control_t *control, claw_im_tg_handle_t owner, const claw_im_gateway_control_t *parent,
                     uint32_t timeout_ms)
{
    control->owner = owner;
    control->parent = parent;
    control->control = (claw_im_gateway_control_t) {
        .stop_requested = stopped, .ctx = control, .deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000
    };
    if (parent && parent->deadline_us > 0 && parent->deadline_us < control->control.deadline_us) {
        control->control.deadline_us = parent->deadline_us;
    }
}

static bool ready(void *ctx)
{
    claw_im_tg_handle_t h = ctx;
    return atomic_load(&h->started);
}

static bool token_valid(const char *token)
{
    if (!token || strnlen(token, TG_TOKEN_BYTES) >= TG_TOKEN_BYTES) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)token; *p; ++p) {
        if (!isalnum(*p) && *p != ':' && *p != '-' && *p != '_') {
            return false;
        }
    }
    return true;
}

esp_err_t claw_im_tg_create(const claw_im_tg_config_t *config, claw_im_tg_handle_t *out)
{
    if (!config || !config->gateway || !out || !token_valid(config->bot_token ? config->bot_token : "") ||
            (config->storage_root_dir && strlen(config->storage_root_dir) >= CLAW_IM_PATH_BYTES) ||
            (config->enable_inbound_attachments && (!config->storage_root_dir || !config->storage_root_dir[0] || !config->max_inbound_file_bytes)) ||
            config->max_inbound_file_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_im_tg_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->gateway = config->gateway;
    h->max_file_bytes = config->max_inbound_file_bytes;
    h->enable_attachments = config->enable_inbound_attachments;
    strcpy(h->token, config->bot_token ? config->bot_token : "");
    strcpy(h->root, config->storage_root_dir ? config->storage_root_dir : "");
    atomic_init(&h->stop, true);
    atomic_init(&h->started, false);
    atomic_init(&h->poll_live, false);
    atomic_init(&h->attachment_live, false);
    h->drained = true;
    h->mutex = xSemaphoreCreateMutex();
    h->attachments = xQueueCreate(TG_ATTACHMENT_QUEUE, sizeof(void *));
    esp_err_t err = h->mutex && h->attachments ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        const claw_im_gateway_platform_ops_t ops = {
            .is_ready = ready, .send_message = tg_send_message, .send_image = tg_send_image, .send_file = tg_send_file
        };
        const claw_im_gateway_platform_config_t platform = {.channel = "telegram", .ops = &ops, .user_ctx = h};
        err = claw_im_gateway_register_platform(h->gateway, &platform);
    }
    if (err != ESP_OK) {
        if (h->attachments) {
            vQueueDelete(h->attachments);
        }
        if (h->mutex) {
            vSemaphoreDelete(h->mutex);
        }
        free(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_tg_set_token(claw_im_tg_handle_t h, const char *token)
{
    if (!h || !token_valid(token)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = h->drained ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK && strcmp(token, h->token)) {
        strcpy(h->token, token);
        h->next_update_id = 0;
    }
    xSemaphoreGive(h->mutex);
    return err;
}

esp_err_t claw_im_tg_start(claw_im_tg_handle_t h)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = ESP_OK;
    if (atomic_load(&h->started)) {
        goto done;
    }
    if (!h->drained || !h->token[0]) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    h->drained = false;
    atomic_store(&h->stop, false);
    claw_task_config_t task = {.name = "tg_attach",
                               .stack_size = 8192,
                               .priority = 5,
                               .core_id = tskNO_AFFINITY,
                               .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                              };
    if (h->enable_attachments) {
        atomic_store(&h->attachment_live, true);
        if (claw_task_create(&task, tg_attachment_task, h, NULL) != pdPASS) {
            atomic_store(&h->attachment_live, false);
            err = ESP_ERR_NO_MEM;
            goto failed;
        }
    }
    task.name = "tg_poll";
    task.stack_size = 6144;
    atomic_store(&h->poll_live, true);
    if (claw_task_create(&task, tg_poll_task, h, NULL) != pdPASS) {
        atomic_store(&h->poll_live, false);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    err = claw_im_gateway_set_platform_enabled(h->gateway, "telegram", true);
    if (err == ESP_OK) {
        atomic_store(&h->started, true);
        goto done;
    }
failed:
    atomic_store(&h->stop, true); // Host must stop/drain even after a partial start failure.
done:
    xSemaphoreGive(h->mutex);
    return err;
}

esp_err_t claw_im_tg_stop(claw_im_tg_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    const claw_im_gateway_control_t wait = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    esp_err_t err = claw_im_gateway_drain_platform(h->gateway, "telegram", 0);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        goto done;    // Includes self-stop from an inbound/outbound Gateway callback.
    }
    atomic_store(&h->started, false);
    atomic_store(&h->stop, true);
    h->drained = false;
    err = claw_im_gateway_drain_platform(h->gateway, "telegram", claw_im_gateway_remaining_ms(&wait, timeout_ms));
    while (err == ESP_OK && (atomic_load(&h->poll_live) || atomic_load(&h->attachment_live))) {
        if (!claw_im_gateway_remaining_ms(&wait, timeout_ms)) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (err == ESP_OK) {
        tg_discard_attachments(h);
        h->drained = true;
    }
done:
    xSemaphoreGive(h->mutex);
    return err;
}

esp_err_t claw_im_tg_delete(claw_im_tg_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = h->drained ? claw_im_gateway_unregister_platform(h->gateway, "telegram") : ESP_ERR_INVALID_STATE;
    xSemaphoreGive(h->mutex);
    if (err != ESP_OK) {
        return err;
    }
    tg_discard_attachments(h);
    vQueueDelete(h->attachments);
    vSemaphoreDelete(h->mutex);
    free(h);
    return ESP_OK;
}
