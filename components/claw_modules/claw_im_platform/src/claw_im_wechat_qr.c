#include "wechat_qr_internal.h"
#include "claw_task.h"
#include "claw_json.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WECHAT_QR_STACK_BYTES 8192
void wechat_qr_status_set_locked(claw_im_wechat_qr_handle_t h, const char *status, const char *message)
{
    // Only fixed, size-checked internal status strings are passed here.
    snprintf(h->status.status, sizeof(h->status.status), "%s", status);
    snprintf(h->status.message, sizeof(h->status.message), "%s", message);
}
esp_err_t claw_im_wechat_qr_create(const claw_im_wechat_qr_config_t *c, claw_im_wechat_qr_handle_t *out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!c)
        return ESP_ERR_INVALID_ARG;
    claw_im_wechat_qr_handle_t h = calloc(1, sizeof(*h));
    if (!h)
        return ESP_ERR_NO_MEM;
    atomic_init(&h->live, false);
    atomic_init(&h->closing, false);
    atomic_init(&h->generation, 0);
    h->lifecycle = xSemaphoreCreateMutex();
    h->mutex = xSemaphoreCreateMutex();
    esp_err_t err = h->lifecycle && h->mutex ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK)
        err = claw_im_wechat_api_create(&(claw_im_wechat_api_config_t){.base_url = c->base_url,
                                                                       .app_id = c->app_id,
                                                                       .client_version = c->client_version,
                                                                       .route_tag = c->route_tag},
                                        &h->api);
    if (err != ESP_OK) {
        claw_im_wechat_qr_delete(h);
        return err;
    }
    const char *base = c->base_url && *c->base_url ? c->base_url : CLAW_IM_WECHAT_DEFAULT_BASE;
    strcpy(h->initial_base, base); // API creation checked the identical bound.
    size_t size = strlen(h->initial_base);
    while (size && h->initial_base[size - 1] == '/')
        h->initial_base[--size] = 0;
    wechat_qr_status_set_locked(h, "idle", "");
    *out = h;
    return ESP_OK;
}
esp_err_t claw_im_wechat_qr_delete(claw_im_wechat_qr_handle_t h)
{
    if (!h)
        return ESP_OK;
    if (h->lifecycle && xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    bool live = atomic_load(&h->live);
    if (h->lifecycle)
        xSemaphoreGive(h->lifecycle);
    if (live)
        return ESP_ERR_INVALID_STATE;
    claw_im_wechat_api_delete(h->api);
    if (h->mutex)
        vSemaphoreDelete(h->mutex);
    if (h->lifecycle)
        vSemaphoreDelete(h->lifecycle);
    volatile unsigned char *p = (volatile unsigned char *)h;
    for (size_t i = 0; i < sizeof(*h); i++)
        p[i] = 0;
    free(h);
    return ESP_OK;
}
esp_err_t claw_im_wechat_qr_start_login(claw_im_wechat_qr_handle_t h, const char *account, bool force)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (!account || !*account)
        account = "default";
    size_t length = strnlen(account, sizeof(h->status.account_id));
    if (length == sizeof(h->status.account_id) || !claw_json_utf8_valid(account, length))
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = atomic_load(&h->closing) ? ESP_ERR_INVALID_STATE : ESP_OK;
    bool changed = false;
    if (err == ESP_OK) {
        if (xSemaphoreTake(h->mutex, pdMS_TO_TICKS(WECHAT_QR_LOCK_MS)) != pdTRUE)
            err = ESP_ERR_TIMEOUT;
        else {
            if (!h->status.active || force) {
                atomic_fetch_add(&h->generation, 1);
                memset(&h->status, 0, sizeof(h->status));
                h->status.active = true;
                strcpy(h->status.account_id, account);
                snprintf(h->status.session_key, sizeof(h->status.session_key),
                         "wxqr-%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32, esp_random(), esp_random(),
                         esp_random(), esp_random());
                wechat_qr_status_set_locked(h, "starting", "正在获取二维码。");
                changed = true;
            }
            xSemaphoreGive(h->mutex);
        }
    }
    if (err == ESP_OK && changed && !atomic_load(&h->live)) {
        atomic_store(&h->live, true);
        if (claw_task_create(&(claw_task_config_t){.name = "wechat_qr",
                                                   .stack_size = WECHAT_QR_STACK_BYTES,
                                                   .priority = 5,
                                                   .core_id = tskNO_AFFINITY,
                                                   .stack_policy = CLAW_TASK_STACK_PREFER_PSRAM},
                             wechat_qr_worker, h, NULL) != pdPASS) {
            atomic_store(&h->live, false);
            err = ESP_ERR_NO_MEM;
            xSemaphoreTake(h->mutex, portMAX_DELAY);
            h->status.active = false;
            wechat_qr_status_set_locked(h, "error", "无法启动扫码登录。");
            xSemaphoreGive(h->mutex);
        }
    }
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_im_wechat_qr_get_status(claw_im_wechat_qr_handle_t h, claw_im_wechat_qr_status_t *out)
{
    if (!h || !out)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->mutex, pdMS_TO_TICKS(WECHAT_QR_LOCK_MS)) != pdTRUE)
        return ESP_ERR_TIMEOUT;
    *out = h->status;
    xSemaphoreGive(h->mutex);
    return ESP_OK;
}
esp_err_t claw_im_wechat_qr_cancel_login(claw_im_wechat_qr_handle_t h)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (xSemaphoreTake(h->mutex, pdMS_TO_TICKS(WECHAT_QR_LOCK_MS)) != pdTRUE)
        err = ESP_ERR_TIMEOUT;
    else {
        atomic_fetch_add(&h->generation, 1);
        memset(&h->status, 0, sizeof(h->status));
        wechat_qr_status_set_locked(h, "cancelled", "已取消微信登录。");
        xSemaphoreGive(h->mutex);
    }
    xSemaphoreGive(h->lifecycle);
    return err;
}
esp_err_t claw_im_wechat_qr_stop(claw_im_wechat_qr_handle_t h, uint32_t timeout_ms)
{
    if (!h)
        return ESP_ERR_INVALID_ARG;
    if (xSemaphoreTake(h->lifecycle, 0) != pdTRUE)
        return ESP_ERR_INVALID_STATE;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    atomic_store(&h->closing, true);
    esp_err_t err = ESP_OK;
    while (xSemaphoreTake(h->mutex, 0) != pdTRUE) {
        if (esp_timer_get_time() >= deadline) {
            err = ESP_ERR_TIMEOUT;
            break;
        }
        vTaskDelay(1);
    }
    if (err == ESP_OK) {
        if (h->status.active) {
            h->status.active = false;
            wechat_qr_status_set_locked(h, "cancelled", "已停止扫码登录。");
        }
        xSemaphoreGive(h->mutex);
        while (atomic_load(&h->live)) {
            if (esp_timer_get_time() >= deadline) {
                err = ESP_ERR_TIMEOUT;
                break;
            }
            vTaskDelay(1);
        }
    }
    xSemaphoreGive(h->lifecycle);
    return err;
}
