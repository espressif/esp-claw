/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "wechat_qr_internal.h"
#include "claw_http_policy.h"
#include "claw_json.h"
#include "claw_task.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
static bool obsolete(void *ctx)
{
    claw_im_wechat_qr_handle_t h = ctx;
    return atomic_load(&h->closing) || atomic_load(&h->generation) != h->job.generation;
}

static bool current_locked(claw_im_wechat_qr_handle_t h)
{
    return !obsolete(h) && h->status.active;
}

static void delay(claw_im_wechat_qr_handle_t h, uint32_t ms)
{
    for (uint32_t elapsed = 0; elapsed < ms && !obsolete(h); elapsed += WECHAT_QR_IDLE_MS) {
        vTaskDelay(pdMS_TO_TICKS(WECHAT_QR_IDLE_MS));
    }
}

static esp_err_t field(const cJSON *root, const char *key, size_t maximum, bool required, const char **out)
{
    *out = NULL;
    const cJSON *item = NULL, *found = NULL;
    cJSON_ArrayForEach(item, root) {
        if (item->string && !strcmp(item->string, key)) {
            if (found) {
                return ESP_ERR_INVALID_RESPONSE;
            }
            found = item;
        }
    }
    if (!found || (!required && cJSON_IsNull(found))) {
        return required ? ESP_ERR_INVALID_RESPONSE : ESP_OK;
    }
    const char *text = cJSON_GetStringValue(found);
    if (!text || strlen(text) >= maximum || (required && !*text) || !claw_json_utf8_valid(text, strlen(text))) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    *out = text;
    return ESP_OK;
}

static void failure(claw_im_wechat_qr_handle_t h, bool expired)
{
    xSemaphoreTake(h->mutex, portMAX_DELAY);
    if (current_locked(h)) {
        h->status.active = false;
        wechat_qr_status_set_locked(h, expired ? "expired" : "error",
                                    expired ? "二维码已多次过期，请重新生成。"
                                    : "扫码登录请求失败，请重新生成二维码。");
    }
    xSemaphoreGive(h->mutex);
}

static esp_err_t begin_code(claw_im_wechat_qr_handle_t h)
{
    h->job.attempts++;
    const claw_im_gateway_control_t control = {.stop_requested = obsolete, .ctx = h};
    cJSON *root = NULL;
    esp_err_t err = claw_im_wechat_api_get_qrcode(h->api, &control, &root);
    const char *code = NULL, *data = NULL;
    if (err == ESP_OK) {
        err = field(root, "qrcode", sizeof(h->job.code), true, &code);
    }
    if (err == ESP_OK) {
        err = field(root, "qrcode_img_content", sizeof(h->status.qr_data_url), true, &data);
    }
    if (err == ESP_OK) {
        strcpy(h->job.code, code);
        strcpy(h->job.base, h->initial_base);
        h->job.code_started = esp_timer_get_time();
        h->job.redirects = 0;
        xSemaphoreTake(h->mutex, portMAX_DELAY);
        if (!current_locked(h)) {
            err = CLAW_IM_ERR_CANCELLED;
        } else {
            strcpy(h->status.qr_data_url, data);
            wechat_qr_status_set_locked(h, "waiting_scan", "等待扫码。");
        }
        xSemaphoreGive(h->mutex);
    }
    cJSON_Delete(root);
    return err;
}

static bool api_base(const char *base)
{
    return base && !strncmp(base, "https://", 8) && !strpbrk(base, "?#") && claw_http_url_allowed(base, "*");
}

static esp_err_t confirmed(claw_im_wechat_qr_handle_t h, const cJSON *root)
{
    const char *token = NULL, *bot = NULL, *user = NULL, *base = NULL;
    esp_err_t err = field(root, "bot_token", sizeof(h->status.token), true, &token);
    if (err == ESP_OK) {
        err = field(root, "ilink_bot_id", sizeof(h->status.account_id), true, &bot);
    }
    if (err == ESP_OK) {
        err = field(root, "ilink_user_id", sizeof(h->status.user_id), false, &user);
    }
    if (err == ESP_OK) {
        err = field(root, "baseurl", sizeof(h->status.base_url), false, &base);
    }
    if (err != ESP_OK) {
        return err;
    }
    for (const unsigned char *p = (const unsigned char *)token; *p; p++) {
        if (*p < 0x21 || *p > 0x7e) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    if (!base || !*base) {
        base = h->job.base;
    }
    if (!api_base(base)) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    xSemaphoreTake(h->mutex, portMAX_DELAY);
    if (!current_locked(h)) {
        err = CLAW_IM_ERR_CANCELLED;
    } else {
        strcpy(h->status.token, token);
        strcpy(h->status.account_id, bot);
        strcpy(h->status.user_id, user ? user : "");
        strcpy(h->status.base_url, base);
        h->status.completed = true;
        h->status.active = false;
        wechat_qr_status_set_locked(h, "confirmed", "微信登录成功，请保存配置。");
    }
    xSemaphoreGive(h->mutex);
    return err;
}

static esp_err_t poll(claw_im_wechat_qr_handle_t h, bool *refresh)
{
    *refresh = false;
    const claw_im_gateway_control_t control = {
        .stop_requested = obsolete, .ctx = h, .deadline_us = h->job.code_started + (int64_t)WECHAT_QR_TTL_MS * 1000
    };
    if (esp_timer_get_time() >= control.deadline_us) {
        *refresh = true;
        return ESP_OK;
    }
    cJSON *root = NULL;
    esp_err_t err = claw_im_wechat_api_get_qr_status(h->api, h->job.base, h->job.code, &control, &root);
    const char *status = NULL;
    if (err == ESP_OK) {
        err = field(root, "status", sizeof(h->status.status), true, &status);
    }
    if (err == ESP_OK && !strcmp(status, "confirmed")) {
        err = confirmed(h, root);
    } else if (err == ESP_OK && !strcmp(status, "expired")) {
        *refresh = true;
    } else if (err == ESP_OK) {
        const char *label = NULL, *message = NULL;
        if (!strcmp(status, "wait")) {
            label = "waiting_scan";
            message = "等待扫码。";
        } else if (!strcmp(status, "scanned")) {
            label = "scanned";
            message = "已扫码，请在微信中确认。";
        } else if (!strcmp(status, "scaned_but_redirect")) {
            const char *host = NULL;
            err = field(root, "redirect_host", sizeof(h->job.base) - 8, true, &host);
            if (err == ESP_OK && (strpbrk(host, "/?#@") || ++h->job.redirects > WECHAT_QR_REDIRECTS)) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
            if (err == ESP_OK) {
                snprintf(h->job.base, sizeof(h->job.base), "https://%s", host);
                if (!api_base(h->job.base)) {
                    err = ESP_ERR_INVALID_RESPONSE;
                }
            }
            label = "redirected";
            message = "登录节点已切换，继续等待确认。";
        } else {
            err = ESP_ERR_INVALID_RESPONSE;
        }
        if (err == ESP_OK) {
            xSemaphoreTake(h->mutex, portMAX_DELAY);
            if (!current_locked(h)) {
                err = CLAW_IM_ERR_CANCELLED;
            } else {
                wechat_qr_status_set_locked(h, label, message);
            }
            xSemaphoreGive(h->mutex);
        }
    }
    cJSON_Delete(root);
    if (err == ESP_ERR_TIMEOUT && !obsolete(h)) {
        *refresh = esp_timer_get_time() >= control.deadline_us;
        return ESP_OK;
    }
    return err;
}

void wechat_qr_worker(void *ctx)
{
    claw_im_wechat_qr_handle_t h = ctx;
    while (!atomic_load(&h->closing)) {
        xSemaphoreTake(h->mutex, portMAX_DELAY);
        bool active = h->status.active;
        uint32_t generation = atomic_load(&h->generation);
        xSemaphoreGive(h->mutex);
        if (!active) {
            memset(&h->job, 0, sizeof(h->job));
            vTaskDelay(pdMS_TO_TICKS(WECHAT_QR_IDLE_MS));
            continue;
        }
        if (h->job.generation != generation) {
            memset(&h->job, 0, sizeof(h->job));
            h->job.generation = generation;
        }
        bool refresh = false;
        esp_err_t err = !*h->job.code ? begin_code(h) : poll(h, &refresh);
        if (obsolete(h)) {
            continue;
        }
        if (err != ESP_OK) {
            failure(h, false);
        } else if (refresh) {
            if (h->job.attempts >= WECHAT_QR_ATTEMPTS) {
                failure(h, true);
            } else {
                memset(h->job.code, 0, sizeof(h->job.code));
                continue;
            }
        }
        delay(h, WECHAT_QR_POLL_GAP_MS);
    }
    memset(&h->job, 0, sizeof(h->job));
    atomic_store(&h->live, false);
    claw_task_delete(NULL);
}
