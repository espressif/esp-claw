// Application-owned native IM gateway and platform lifecycles.
#include "app_im_gateway.h"
#include "claw_im_attachment.h"
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include "esp_timer.h"
#include <string.h>
#include "sdkconfig.h"
#if CONFIG_APP_CLAW_IM_TG
#include "claw_im_tg.h"
#endif
#if CONFIG_APP_CLAW_IM_QQ
#include "claw_im_qq.h"
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
#include "claw_im_feishu.h"
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
#include "claw_im_wechat.h"
#endif
typedef struct {
    claw_im_gateway_handle_t gateway;
    claw_im_local_handle_t local;
    char attachment_root[CLAW_IM_PATH_BYTES];
#if CONFIG_APP_CLAW_IM_TG
    claw_im_tg_handle_t tg;
#endif
#if CONFIG_APP_CLAW_IM_QQ
    claw_im_qq_handle_t qq;
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    claw_im_feishu_handle_t feishu;
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
    claw_im_wechat_handle_t wechat;
    claw_im_wechat_qr_handle_t wechat_qr;
#endif
} app_im_gateway_state_t;
static app_im_gateway_state_t *s_im;
claw_im_local_handle_t app_im_local_get(void)
{
    return s_im ? s_im->local : NULL;
}
claw_im_gateway_handle_t app_im_gateway_get(void)
{
    return s_im ? s_im->gateway : NULL;
}
claw_im_wechat_qr_handle_t app_im_wechat_qr_get(void)
{
#if CONFIG_APP_CLAW_IM_WECHAT
    return s_im ? s_im->wechat_qr : NULL;
#else
    return NULL;
#endif
}
esp_err_t app_im_gateway_create(claw_im_gateway_inbound_handler_fn inbound, void *ctx)
{
    if (s_im) return ESP_ERR_INVALID_STATE;
    s_im = calloc(1, sizeof(*s_im));
    if (!s_im) return ESP_ERR_NO_MEM;
    const claw_im_gateway_config_t config = {.inbound_handler = inbound, .inbound_user_ctx = ctx};
    esp_err_t err = claw_im_gateway_create(&config, &s_im->gateway);
    if (err != ESP_OK) { free(s_im); s_im = NULL; return err; }
#if CONFIG_APP_CLAW_IM_LOCAL
    err = claw_im_local_create(&(claw_im_local_config_t){.gateway = s_im->gateway, .log_messages = true}, &s_im->local);
    if (err == ESP_OK)
        err = claw_im_local_start(s_im->local);
    if (err != ESP_OK) {
        // Retain the complete owner if cleanup cannot quiesce a borrowed callback.
        esp_err_t cleanup = app_im_gateway_stop(0);
        if (cleanup == ESP_OK)
            cleanup = app_im_gateway_delete();
        return cleanup == ESP_OK ? err : cleanup;
    }
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
    err = claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t){0}, &s_im->wechat_qr);
    if (err != ESP_OK) {
        esp_err_t cleanup = app_im_gateway_stop(0);
        if (cleanup == ESP_OK)
            cleanup = app_im_gateway_delete();
        return cleanup == ESP_OK ? err : cleanup;
    }
#endif
    return ESP_OK;
}
#if CONFIG_APP_CLAW_IM_TG
static esp_err_t configure_tg(const telegram_settings_t *config, const char *root)
{
    esp_err_t err;
    if (!s_im->tg) {
        const claw_im_tg_config_t tg = {.gateway = s_im->gateway,
                                        .bot_token = config->tg_bot_token,
                                        .storage_root_dir = root,
                                        .max_inbound_file_bytes = 2 * 1024 * 1024,
                                        .enable_inbound_attachments = true};
        err = claw_im_tg_create(&tg, &s_im->tg);
    } else {
        err = claw_im_tg_stop(s_im->tg, 5000);
        if (err == ESP_OK)
            err = claw_im_tg_set_token(s_im->tg, config->tg_bot_token);
    }
    if (err == ESP_OK && config->tg_bot_token[0] && !strcmp(config->telegram_enabled, "true"))
        err = claw_im_tg_start(s_im->tg);
    return err;
}
#endif
#if CONFIG_APP_CLAW_IM_QQ
static esp_err_t configure_qq(const qq_settings_t *config, const char *root)
{
    int type = 0;
    if (config->qq_msg_type[0] && strcmp(config->qq_msg_type, "0")) {
        if (strcmp(config->qq_msg_type, "2"))
            return ESP_ERR_INVALID_ARG;
        type = 2;
    }
    esp_err_t err;
    if (!s_im->qq) {
        const claw_im_qq_config_t qq = {.gateway = s_im->gateway,
                                        .app_id = config->qq_app_id,
                                        .app_secret = config->qq_app_secret,
                                        .storage_root_dir = root,
                                        .max_inbound_file_bytes = 2 * 1024 * 1024,
                                        .enable_inbound_attachments = true,
                                        .message_type = type};
        err = claw_im_qq_create(&qq, &s_im->qq);
    } else {
        err = claw_im_qq_stop(s_im->qq, 5000);
        if (err == ESP_OK)
            err = claw_im_qq_set_credentials(s_im->qq, config->qq_app_id, config->qq_app_secret, type);
    }
    if (err == ESP_OK && config->qq_app_id[0] && config->qq_app_secret[0] &&
        !strcmp(config->qq_enabled, "true"))
        err = claw_im_qq_start(s_im->qq);
    return err;
}
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
static esp_err_t configure_feishu(const feishu_settings_t *config, const char *root)
{
    esp_err_t err;
    if (!s_im->feishu) {
        const claw_im_feishu_config_t feishu = {.gateway = s_im->gateway,
                                                .app_id = config->feishu_app_id,
                                                .app_secret = config->feishu_app_secret,
                                                .storage_root_dir = root,
                                                .max_inbound_file_bytes = 2 * 1024 * 1024,
                                                .enable_inbound_attachments = true};
        err = claw_im_feishu_create(&feishu, &s_im->feishu);
    } else {
        err = claw_im_feishu_stop(s_im->feishu, 5000);
        if (err == ESP_OK)
            err = claw_im_feishu_set_credentials(s_im->feishu, config->feishu_app_id, config->feishu_app_secret);
    }
    if (err == ESP_OK && config->feishu_app_id[0] && config->feishu_app_secret[0] &&
        !strcmp(config->feishu_enabled, "true"))
        err = claw_im_feishu_start(s_im->feishu);
    return err;
}
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
static esp_err_t configure_wechat(const wechat_settings_t *config, const char *root)
{
    const claw_im_wechat_client_config_t client = {.token = config->wechat_token,
                                                   .base_url = config->wechat_base_url,
                                                   .cdn_base_url = config->wechat_cdn_base_url};
    esp_err_t err;
    if (!s_im->wechat) {
        err = claw_im_wechat_create(&(claw_im_wechat_config_t){.gateway = s_im->gateway,
                                                               .client = &client,
                                                               .storage_root_dir = root,
                                                               .max_inbound_file_bytes = 2 * 1024 * 1024,
                                                               .enable_inbound_attachments = true},
                                    &s_im->wechat);
    } else {
        err = claw_im_wechat_stop(s_im->wechat, 5000);
        if (err == ESP_OK)
            err = claw_im_wechat_set_client(s_im->wechat, &client);
    }
    if (err == ESP_OK && config->wechat_token[0] && !strcmp(config->wechat_enabled, "true"))
        err = claw_im_wechat_start(s_im->wechat);
    return err;
}
#endif
esp_err_t app_im_gateway_configure(const char *channel, const void *value, const char *root)
{
    if (!channel || !value || !s_im || !s_im->gateway) return ESP_ERR_INVALID_ARG;
    if (root && strlcpy(s_im->attachment_root, root, sizeof(s_im->attachment_root)) >= sizeof(s_im->attachment_root)) return ESP_ERR_INVALID_SIZE;
    esp_err_t err = ESP_ERR_NOT_SUPPORTED;
#if CONFIG_APP_CLAW_IM_TG
    if (!strcmp(channel, "im.telegram")) {
        const telegram_settings_t *config = value;
        err = settings_schema_validate(&telegram_settings_schema, config, NULL);
        if (err != ESP_OK) return err;
        if (strcmp(config->telegram_enabled, "true") || !(config->tg_bot_token[0])) {
            if (!s_im->tg) return ESP_OK;
            err = claw_im_tg_stop(s_im->tg, 5000);
            if (err == ESP_OK) err = claw_im_tg_delete(s_im->tg);
            if (err == ESP_OK) s_im->tg = NULL;
            return err;
        }
        return configure_tg(config, s_im->attachment_root);
    }
#endif
#if CONFIG_APP_CLAW_IM_QQ
    if (!strcmp(channel, "im.qq")) {
        const qq_settings_t *config = value;
        err = settings_schema_validate(&qq_settings_schema, config, NULL);
        if (err != ESP_OK) return err;
        if (strcmp(config->qq_enabled, "true") || !(config->qq_app_id[0] && config->qq_app_secret[0])) {
            if (!s_im->qq) return ESP_OK;
            err = claw_im_qq_stop(s_im->qq, 5000);
            if (err == ESP_OK) err = claw_im_qq_delete(s_im->qq);
            if (err == ESP_OK) s_im->qq = NULL;
            return err;
        }
        return configure_qq(config, s_im->attachment_root);
    }
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    if (!strcmp(channel, "im.feishu")) {
        const feishu_settings_t *config = value;
        err = settings_schema_validate(&feishu_settings_schema, config, NULL);
        if (err != ESP_OK) return err;
        if (strcmp(config->feishu_enabled, "true") || !(config->feishu_app_id[0] && config->feishu_app_secret[0])) {
            if (!s_im->feishu) return ESP_OK;
            err = claw_im_feishu_stop(s_im->feishu, 5000);
            if (err == ESP_OK) err = claw_im_feishu_delete(s_im->feishu);
            if (err == ESP_OK) s_im->feishu = NULL;
            return err;
        }
        return configure_feishu(config, s_im->attachment_root);
    }
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
    if (!strcmp(channel, "im.wechat")) {
        const wechat_settings_t *config = value;
        err = settings_schema_validate(&wechat_settings_schema, config, NULL);
        if (err != ESP_OK) return err;
        if (strcmp(config->wechat_enabled, "true") || !(config->wechat_token[0])) {
            if (!s_im->wechat) return ESP_OK;
            err = claw_im_wechat_stop(s_im->wechat, 5000);
            if (err == ESP_OK) err = claw_im_wechat_delete(s_im->wechat);
            if (err == ESP_OK) s_im->wechat = NULL;
            return err;
        }
        return configure_wechat(config, s_im->attachment_root);
    }
#endif
    return err;
}

esp_err_t app_im_gateway_stop(uint32_t timeout_ms)
{
    if (!s_im) return ESP_OK;
    const claw_im_gateway_control_t wait = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    esp_err_t err = ESP_OK;
#if CONFIG_APP_CLAW_IM_WECHAT
    if (s_im->wechat)
        err = claw_im_wechat_stop(s_im->wechat, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
    if (s_im->wechat_qr)
        err = claw_im_wechat_qr_stop(s_im->wechat_qr, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    if (s_im->feishu)
        err = claw_im_feishu_stop(s_im->feishu, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
#if CONFIG_APP_CLAW_IM_QQ
    if (s_im->qq)
        err = claw_im_qq_stop(s_im->qq, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
#if CONFIG_APP_CLAW_IM_TG
    if (s_im->tg)
        err = claw_im_tg_stop(s_im->tg, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
    err = s_im->local ? claw_im_local_stop(s_im->local, claw_im_gateway_remaining_ms(&wait, timeout_ms)) : ESP_OK;
    if (err != ESP_OK)
        return err;
    return s_im->gateway ? claw_im_gateway_stop(s_im->gateway, claw_im_gateway_remaining_ms(&wait, timeout_ms)) : ESP_OK;
}
esp_err_t app_im_gateway_delete(void)
{
    if (!s_im) return ESP_OK;
    esp_err_t err = ESP_OK;
#if CONFIG_APP_CLAW_IM_WECHAT
    err = claw_im_wechat_delete(s_im->wechat);
    if (err != ESP_OK)
        return err;
    s_im->wechat = NULL;
    err = claw_im_wechat_qr_delete(s_im->wechat_qr);
    if (err != ESP_OK)
        return err;
    s_im->wechat_qr = NULL;
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    err = claw_im_feishu_delete(s_im->feishu);
    if (err != ESP_OK)
        return err;
    s_im->feishu = NULL;
#endif
#if CONFIG_APP_CLAW_IM_QQ
    err = claw_im_qq_delete(s_im->qq);
    if (err != ESP_OK)
        return err;
    s_im->qq = NULL;
#endif
#if CONFIG_APP_CLAW_IM_TG
    err = claw_im_tg_delete(s_im->tg);
    if (err != ESP_OK)
        return err;
    s_im->tg = NULL;
#endif
    err = claw_im_local_delete(s_im->local);
    if (err != ESP_OK)
        return err;
    s_im->local = NULL;
    err = claw_im_gateway_delete(s_im->gateway);
    if (err == ESP_OK) { free(s_im); s_im = NULL; }
    return err;
}
