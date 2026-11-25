/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// FEISHU lifecycle never touches the SDK WebSocket; its owning worker closes it before leaving.
#include "feishu_internal.h"
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

static bool stopped(void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    return atomic_load(&h->stop);
}

static esp_err_t send_message(const claw_im_gateway_message_t *m, void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    return claw_im_feishu_api_send_message(h->api, m);
}

static esp_err_t send_image(const claw_im_gateway_media_t *m, void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    return claw_im_feishu_api_send_image(h->api, m);
}

static esp_err_t send_file(const claw_im_gateway_media_t *m, void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    return claw_im_feishu_api_send_file(h->api, m);
}

static esp_err_t create_api(claw_im_feishu_handle_t h, const char *id, const char *secret,
                            claw_im_feishu_api_handle_t *out)
{
    return claw_im_feishu_api_create(
    &(claw_im_feishu_api_config_t) {
        .app_id = id, .app_secret = secret, .stop_requested = stopped, .stop_ctx = h
    },
    out);
}

static bool ready(void *ctx)
{
    claw_im_feishu_handle_t h = ctx;
    return atomic_load(&h->started);
}

static bool credentials_valid(const char *id, const char *secret)
{
    return id && secret && strlen(id) < FEISHU_APP_ID_BYTES && strlen(secret) < FEISHU_SECRET_BYTES;
}

esp_err_t claw_im_feishu_create(const claw_im_feishu_config_t *c, claw_im_feishu_handle_t *out)
{
    if (!c || !c->gateway || !out ||
            !credentials_valid(c->app_id ? c->app_id : "", c->app_secret ? c->app_secret : "") ||
            (c->storage_root_dir && strlen(c->storage_root_dir) >= CLAW_IM_PATH_BYTES) ||
            (c->enable_inbound_attachments && (!c->storage_root_dir || !c->storage_root_dir[0] || !c->max_inbound_file_bytes)) ||
            c->max_inbound_file_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    claw_im_feishu_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->gateway = c->gateway;
    h->drained = true;
    strcpy(h->app_id, c->app_id ? c->app_id : "");
    strcpy(h->secret, c->app_secret ? c->app_secret : "");
    strcpy(h->root, c->storage_root_dir ? c->storage_root_dir : "");
    h->enable_attachments = c->enable_inbound_attachments;
    h->max_file_bytes = c->max_inbound_file_bytes;
    atomic_init(&h->stop, true);
    atomic_init(&h->started, false);
    atomic_init(&h->connection_live, false);
    atomic_init(&h->inbound_live, false);
    h->mutex = xSemaphoreCreateMutex();
    h->frames = xQueueCreate(FEISHU_QUEUE_SIZE, sizeof(char *));
    esp_err_t err = h->mutex && h->frames ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK) {
        err = create_api(h, h->app_id, h->secret, &h->api);
    }
    if (err == ESP_OK) {
        const claw_im_gateway_platform_ops_t ops = {
            .is_ready = ready, .send_message = send_message, .send_image = send_image, .send_file = send_file
        };
        err = claw_im_gateway_register_platform(
        h->gateway, &(claw_im_gateway_platform_config_t) {
            .channel = "feishu", .ops = &ops, .user_ctx = h
        });
    }
    if (err != ESP_OK) {
        if (h->frames) {
            vQueueDelete(h->frames);
        }
        claw_im_feishu_api_delete(h->api);
        if (h->mutex) {
            vSemaphoreDelete(h->mutex);
        }
        free(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_feishu_set_credentials(claw_im_feishu_handle_t h, const char *id, const char *secret)
{
    if (!h || !credentials_valid(id, secret)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = h->drained ? ESP_OK : ESP_ERR_INVALID_STATE;
    if (err == ESP_OK) {
        if (strcmp(h->app_id, id) || strcmp(h->secret, secret)) {
            claw_im_feishu_api_handle_t next = NULL;
            err = create_api(h, id, secret, &next);
            if (err == ESP_OK) {
                claw_im_feishu_api_delete(h->api);
                h->api = next;
                strcpy(h->app_id, id);
                strcpy(h->secret, secret);
                memset(h->seen, 0, sizeof(h->seen));
                h->seen_next = 0;
            }
        }
    }
    xSemaphoreGive(h->mutex);
    return err;
}

esp_err_t claw_im_feishu_start(claw_im_feishu_handle_t h)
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
    if (!h->drained || !h->app_id[0] || !h->secret[0]) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    h->drained = false;
    atomic_store(&h->stop, false);
    claw_task_config_t task = {.name = "feishu_inbound",
                               .stack_size = 8192,
                               .priority = 5,
                               .core_id = tskNO_AFFINITY,
                               .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM
                              };
    atomic_store(&h->inbound_live, true);
    if (claw_task_create(&task, feishu_inbound_task, h, NULL) != pdPASS) {
        atomic_store(&h->inbound_live, false);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    task.name = "feishu_connect";
    task.stack_size = 6144;
    atomic_store(&h->connection_live, true);
    if (claw_task_create(&task, feishu_connection_task, h, NULL) != pdPASS) {
        atomic_store(&h->connection_live, false);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    err = claw_im_gateway_set_platform_enabled(h->gateway, "feishu", true);
    if (err == ESP_OK) {
        atomic_store(&h->started, true);
        goto done;
    }
failed:
    atomic_store(&h->stop, true);
done:
    xSemaphoreGive(h->mutex);
    return err;
}

esp_err_t claw_im_feishu_stop(claw_im_feishu_handle_t h, uint32_t timeout_ms)
{
    if (!h) {
        return ESP_ERR_INVALID_ARG;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    const claw_im_gateway_control_t wait = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    esp_err_t err = claw_im_gateway_drain_platform(h->gateway, "feishu", 0);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        goto done;
    }
    atomic_store(&h->started, false);
    atomic_store(&h->stop, true);
    h->drained = false;
    err = claw_im_gateway_drain_platform(h->gateway, "feishu", claw_im_gateway_remaining_ms(&wait, timeout_ms));
    while (err == ESP_OK && (atomic_load(&h->connection_live) || atomic_load(&h->inbound_live))) {
        if (!claw_im_gateway_remaining_ms(&wait, timeout_ms)) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (err == ESP_OK) {
        feishu_discard_frames(h);
        h->drained = true;
    }
done:
    xSemaphoreGive(h->mutex);
    return err;
}

esp_err_t claw_im_feishu_delete(claw_im_feishu_handle_t h)
{
    if (!h) {
        return ESP_OK;
    }
    if (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = h->drained ? claw_im_gateway_unregister_platform(h->gateway, "feishu") : ESP_ERR_INVALID_STATE;
    xSemaphoreGive(h->mutex);
    if (err != ESP_OK) {
        return err;
    }
    feishu_discard_frames(h);
    vQueueDelete(h->frames);
    claw_im_feishu_api_delete(h->api);
    vSemaphoreDelete(h->mutex);
    free(h);
    return ESP_OK;
}
