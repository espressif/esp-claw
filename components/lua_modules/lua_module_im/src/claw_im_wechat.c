/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Messaging lifecycle owns workers and gateway leases; QR login is independent.
#include "wechat_internal.h"
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

bool wechat_stopped(void *ctx)
{
    claw_im_wechat_handle_t h = ctx;
    return atomic_load(&h->stop);
}
static esp_err_t create_api(claw_im_wechat_handle_t h, const claw_im_wechat_client_config_t *c,
                            claw_im_wechat_api_handle_t *out)
{
    return claw_im_wechat_api_create(&(claw_im_wechat_api_config_t){.token = c ? c->token : NULL,
                                                                    .base_url = c ? c->base_url : NULL,
                                                                    .cdn_base_url = c ? c->cdn_base_url : NULL,
                                                                    .app_id = c ? c->app_id : NULL,
                                                                    .client_version = c ? c->client_version : NULL,
                                                                    .route_tag = c ? c->route_tag : NULL,
                                                                    .stop_requested = wechat_stopped,
                                                                    .stop_ctx = h},
                                     out);
}
static bool ready(void *ctx)
{
    claw_im_wechat_handle_t h = ctx;
    return atomic_load(&h->started);
}
esp_err_t claw_im_wechat_create(const claw_im_wechat_config_t *c, claw_im_wechat_handle_t *out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!c || !c->gateway || (c->storage_root_dir && strlen(c->storage_root_dir) >= CLAW_IM_PATH_BYTES) ||
        (c->enable_inbound_attachments && (!c->storage_root_dir || !c->storage_root_dir[0] || !c->max_inbound_file_bytes)) ||
        c->max_inbound_file_bytes > CLAW_IM_ATTACHMENT_MAX_BYTES)
        return ESP_ERR_INVALID_ARG;
    claw_im_wechat_handle_t h = calloc(1, sizeof(*h));
    if (!h)
        return ESP_ERR_NO_MEM;
    h->gateway = c->gateway;
    h->drained = true;
    strcpy(h->root, c->storage_root_dir ? c->storage_root_dir : "");
    h->enable_attachments = c->enable_inbound_attachments;
    h->max_file_bytes = c->max_inbound_file_bytes;
    atomic_init(&h->stop, true);
    atomic_init(&h->started, false);
    atomic_init(&h->poll_live, false);
    atomic_init(&h->inbound_live, false);
    h->lifecycle = xSemaphoreCreateMutex();
    h->chats_mutex = xSemaphoreCreateMutex();
    h->poll_ms = CLAW_IM_WECHAT_POLL_MS;
    h->messages = xQueueCreate(WECHAT_QUEUE_ITEMS, sizeof(wechat_message_t *));
    esp_err_t err = h->lifecycle && h->chats_mutex && h->messages ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK)
        err = create_api(h, c->client, &h->api);
    if (err == ESP_OK) {
        const claw_im_gateway_platform_ops_t ops = {
            .is_ready = ready, .send_message = wechat_send_message, .send_image = wechat_send_image};
        err = claw_im_gateway_register_platform(
            h->gateway, &(claw_im_gateway_platform_config_t){.channel = "wechat", .ops = &ops, .user_ctx = h});
    }
    if (err != ESP_OK) {
        if (h->messages)
            vQueueDelete(h->messages);
        claw_im_wechat_api_delete(h->api);
        if (h->lifecycle)
            vSemaphoreDelete(h->lifecycle);
        if (h->chats_mutex)
            vSemaphoreDelete(h->chats_mutex);
        free(h);
        return err;
    }
    *out = h;
    return ESP_OK;
}
static bool same_client(claw_im_wechat_api_handle_t a, claw_im_wechat_api_handle_t b)
{
    return !strcmp(a->token, b->token) && !strcmp(a->base, b->base) && !strcmp(a->cdn, b->cdn) &&
           !strcmp(a->app, b->app) && !strcmp(a->version, b->version) && !strcmp(a->route, b->route);
}
esp_err_t claw_im_wechat_set_client(claw_im_wechat_handle_t h, const claw_im_wechat_client_config_t *c)
{
    if (!h || !c)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = h->drained ? ESP_OK : ESP_ERR_INVALID_STATE;
    claw_im_wechat_api_handle_t next = NULL;
    if (err == ESP_OK)
        err = create_api(h, c, &next);
    if (err == ESP_OK && !same_client(h->api, next)) {
        claw_im_wechat_api_handle_t old = h->api;
        h->api = next;
        next = old;
        wechat_clear_chats(h);
        memset(h->seen, 0, sizeof(h->seen));
        h->seen_next = 0;
        free(h->cursor);
        h->cursor = NULL;
        h->poll_ms = CLAW_IM_WECHAT_POLL_MS;
    }
    claw_im_wechat_api_delete(next);
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_im_wechat_start(claw_im_wechat_handle_t h)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (atomic_load(&h->started))
        goto done;
    if (!h->drained || !h->api->token[0]) {
        err = ESP_ERR_INVALID_STATE;
        goto done;
    }
    h->drained = false;
    atomic_store(&h->stop, false);
    claw_task_config_t task = {.name = "wechat_inbound",
                               .stack_size = 8192,
                               .priority = 5,
                               .core_id = tskNO_AFFINITY,
                               .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM};
    atomic_store(&h->inbound_live, true);
    if (claw_task_create(&task, wechat_inbound_task, h, NULL) != pdPASS) {
        atomic_store(&h->inbound_live, false);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    task.name = "wechat_connect";
    task.stack_size = 6144;
    atomic_store(&h->poll_live, true);
    if (claw_task_create(&task, wechat_poll_task, h, NULL) != pdPASS) {
        atomic_store(&h->poll_live, false);
        err = ESP_ERR_NO_MEM;
        goto failed;
    }
    err = claw_im_gateway_set_platform_enabled(h->gateway, "wechat", true);
    if (err == ESP_OK) {
        atomic_store(&h->started, true);
        goto done;
    }
failed:
    atomic_store(&h->stop, true);
done:
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_im_wechat_stop(claw_im_wechat_handle_t h, uint32_t timeout_ms)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    const claw_im_gateway_control_t wait = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    esp_err_t err = claw_im_gateway_drain_platform(h->gateway, "wechat", 0);
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT)
        goto done;
    atomic_store(&h->started, false);
    atomic_store(&h->stop, true);
    h->drained = false;
    err = claw_im_gateway_drain_platform(h->gateway, "wechat", claw_im_gateway_remaining_ms(&wait, timeout_ms));
    while (err == ESP_OK && (atomic_load(&h->poll_live) || atomic_load(&h->inbound_live))) {
        if (!claw_im_gateway_remaining_ms(&wait, timeout_ms)) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    if (err == ESP_OK) {
        wechat_discard_messages(h);
        h->drained = true;
    }
done:
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_im_wechat_delete(claw_im_wechat_handle_t h)
{
    if (!h)
        return ESP_OK;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = h->drained ? claw_im_gateway_unregister_platform(h->gateway, "wechat") : ESP_ERR_INVALID_STATE;
    xSemaphoreGive(h->lifecycle);
    if (err != ESP_OK)
        return err;
    wechat_discard_messages(h);
    vQueueDelete(h->messages);
    claw_im_wechat_api_delete(h->api);
    wechat_clear_chats(h);
    free(h->cursor);
    vSemaphoreDelete(h->chats_mutex);
    vSemaphoreDelete(h->lifecycle);
    free(h);
    return ESP_OK;
}
