/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "claw_im_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_check.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "sdkconfig.h"
#if CONFIG_CLAW_IM_TG
#include "claw_im_tg.h"
#endif
#if CONFIG_CLAW_IM_QQ
#include "claw_im_qq.h"
#endif
#if CONFIG_CLAW_IM_FEISHU
#include "claw_im_feishu.h"
#endif
#if CONFIG_CLAW_IM_WECHAT
#include "claw_im_wechat.h"
#endif

#define IM_HOST_BINDINGS_NAMESPACE "claw_im"
#define IM_HOST_MESSAGE_EVENT      "message"
#define IM_HOST_RECONFIGURE_MS     5000

static const char *TAG = "im_host";

struct claw_im_host_t {
    agent_host_handle_t agent;
    bool observing;
    claw_im_host_publish_fn publish;
    void *publish_ctx;
    claw_im_gateway_handle_t gateway;
    claw_im_local_handle_t local;
    claw_im_wechat_qr_handle_t wechat_qr;
    claw_im_session_handle_t session;
    claw_im_catalog_handle_t catalog;
    size_t max_inbound_file_bytes;
    char attachment_root[CLAW_IM_PATH_BYTES];
#if CONFIG_CLAW_IM_TG
    claw_im_tg_handle_t tg;
#endif
#if CONFIG_CLAW_IM_QQ
    claw_im_qq_handle_t qq;
#endif
#if CONFIG_CLAW_IM_FEISHU
    claw_im_feishu_handle_t feishu;
#endif
#if CONFIG_CLAW_IM_WECHAT
    claw_im_wechat_handle_t wechat;
#endif
};

static void hint_done(esp_err_t result, void *ctx)
{
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Approval hint failed: %s", esp_err_to_name(result));
    }
}

static bool native_buttons(const char *channel)
{
    return !strcmp(channel, "telegram") || !strcmp(channel, "feishu");
}

static esp_err_t handle_button(claw_im_host_handle_t h, const claw_im_gateway_inbound_event_t *in)
{
    // Only platform callbacks reach here. Validate both IDs against the live chat binding.
    const char *data = in->text;
    if (!native_buttons(in->channel) || !data || (strncmp(data, "claw:y:", 7) && strncmp(data, "claw:n:", 7)) ||
            strlen(data + 7) != 16 || strspn(data + 7, "0123456789abcdef") != 16) {
        return ESP_ERR_INVALID_ARG;
    }
    uint64_t ids = strtoull(data + 7, NULL, 16);
    uint32_t session = ids >> 32, request = (uint32_t)ids, current = 0;
    agent_host_operation_t op;
    if (!session || !request || claw_im_session_get_input_request(h->session, in->channel, in->chat_id, session, &current) != ESP_OK ||
            current != request || !agent_host_session_operation(h->agent, session, &op) || op.request_id != request) {
        return ESP_ERR_INVALID_STATE;
    }
    char confirm[24];
    snprintf(confirm, sizeof(confirm), "确认 %u", (unsigned)op.code);
    return agent_host_session_respond_im(h->agent, in->channel, in->chat_id, in->sender_id, session, request,
                                         data[5] == 'y' ? confirm : "取消");
}

static esp_err_t im_host_publish(const claw_event_t *event, void *ctx)
{
    claw_im_host_handle_t handle = ctx;
    if (event->request_id) {
        agent_host_operation_t op;
        bool operation = agent_host_session_operation(handle->agent, event->session_id, &op);
        bool buttons = native_buttons(event->source_channel);
        if (operation && !strcmp(event->source, "web") && strcmp(event->source_channel, "web")) {
            return ESP_ERR_INVALID_STATE;
        }
        esp_err_t err = operation && buttons ? ESP_ERR_INVALID_ARG :
                        agent_host_session_respond_im(handle->agent, event->source_channel, event->chat_id, event->sender_id,
                                                      event->session_id, event->request_id, event->text);
        // Web IM shows the HTTP failure in the composer. Only push hints to external chats.
        if (operation && strcmp(event->source, "web") && (err == ESP_ERR_INVALID_ARG || err == ESP_ERR_NOT_ALLOWED)) {
            const claw_im_gateway_message_t hint = {
                .channel = event->source_channel, .chat_id = event->chat_id, .message_id = event->message_id,
                .message = buttons ? "操作仍在等待，请发起人使用原消息的按钮。" :
                "操作仍在等待，请发起人回复「确认 四位码」或「取消」。其他消息未发送。"
            };
            (void)claw_im_gateway_try_send_message_async(handle->gateway, &hint, hint_done, NULL);
            return ESP_OK;
        }
        return err;
    }
    return handle->publish ? handle->publish(event, handle->publish_ctx) : ESP_ERR_NOT_SUPPORTED;
}

// Web input resumes the pending request of its bound session.
static esp_err_t im_host_publish_web(const claw_event_t *event, void *ctx)
{
    claw_im_host_handle_t handle = ctx;
    // Never reinterpret a stale reply as a fresh user turn or a permission answer.
    agent_host_operation_t op;
    bool active = agent_host_session_operation(handle->agent, event->session_id, &op);
    if (event->request_id || active) {
        if (!active || event->request_id != op.request_id || strcmp(event->source_channel, "web")) {
            return ESP_ERR_INVALID_STATE;
        }
        return im_host_publish(event, ctx);
    }
    static const char prefix[] = "确认 ";
    const size_t prefix_len = sizeof(prefix) - 1;
    if (!strncmp(event->text, prefix, prefix_len) && strlen(event->text + prefix_len) == 4 &&
            strspn(event->text + prefix_len, "0123456789") == 4) {
        return ESP_ERR_INVALID_STATE;
    }
    claw_event_t *input = malloc(sizeof(*input));
    if (!input) {
        return ESP_ERR_NO_MEM;
    }
    *input = *event; // Borrowed strings remain live through the copying publisher.
    esp_err_t err = claw_im_session_get_input_request(handle->session, event->source_channel, event->chat_id,
                                                      event->session_id, &input->request_id);
    if (err == ESP_OK) {
        err = im_host_publish(input, handle);
    }
    free(input);
    return err;
}

// Plain text messages enter their chat Session; other platform events are routed as-is.
static esp_err_t im_host_inbound(const claw_im_gateway_inbound_event_t *inbound, void *ctx)
{
    claw_im_host_handle_t handle = ctx;
    if (!inbound) {
        return ESP_ERR_INVALID_ARG;
    }
    const char *event_type = inbound->event_type && inbound->event_type[0] ? inbound->event_type : IM_HOST_MESSAGE_EVENT;
    if (!strcmp(event_type, CLAW_IM_APPROVAL_EVENT)) {
        return handle_button(handle, inbound);
    }
    if (strcmp(event_type, IM_HOST_MESSAGE_EVENT) == 0 && inbound->text && inbound->text[0]) {
        return claw_im_session_publish_message(handle->session, inbound->source, inbound->channel, inbound->chat_id,
                                               CLAW_AGENT_SESSION_PERSISTENCE_PERSISTENT, inbound->text,
                                               inbound->sender_id, inbound->message_id);
    }

    claw_event_t *event = calloc(1, sizeof(*event));
    if (!event) {
        return ESP_ERR_NO_MEM;
    }
    strlcpy(event->source, inbound->source, sizeof(event->source));
    strlcpy(event->event_type, event_type, sizeof(event->event_type));
    strlcpy(event->source_channel, inbound->channel, sizeof(event->source_channel));
    strlcpy(event->chat_id, inbound->chat_id, sizeof(event->chat_id));
    if (inbound->sender_id) {
        strlcpy(event->sender_id, inbound->sender_id, sizeof(event->sender_id));
    }
    strlcpy(event->message_id, inbound->message_id, sizeof(event->message_id));
    if (inbound->content_type) {
        strlcpy(event->content_type, inbound->content_type, sizeof(event->content_type));
    }
    event->timestamp_ms = inbound->timestamp_ms > 0 ? inbound->timestamp_ms : esp_timer_get_time() / 1000;
    event->session_policy = CLAW_SESSION_POLICY_CHAT;
    snprintf(event->event_id, sizeof(event->event_id), "im-%lld", (long long)event->timestamp_ms);
    event->text = (char *)(inbound->text ? inbound->text : "");
    event->payload_json = (char *)(inbound->payload_json ? inbound->payload_json : "{}");
    esp_err_t err = im_host_publish(event, handle);
    free(event);
    return err;
}

// Keeps IM bindings and the Web catalog in step with Agent Sessions; never claims.
static bool im_host_observe_agent(const agent_host_event_t *event, void *ctx)
{
    claw_im_host_handle_t handle = ctx;
    if (event->kind == AGENT_HOST_RESPONDED) {
        (void)claw_im_session_clear_input_request(handle->session, event->session_id, event->request_id);
        return false;
    }
    if (event->kind == AGENT_HOST_DELETED) {
        (void)claw_im_session_forget(handle->session, event->session_id);
        return false;
    }
    switch (event->event->kind) {
    case CLAW_AGENT_EVENT_KIND_OUTPUT_DELTA:
    case CLAW_AGENT_EVENT_KIND_OUTPUT_END:
    case CLAW_AGENT_EVENT_KIND_TOOL_STARTED:
    case CLAW_AGENT_EVENT_KIND_CANCELLED:
    case CLAW_AGENT_EVENT_KIND_INTERRUPTED:
        return false;
    case CLAW_AGENT_EVENT_KIND_TURN_ENDED:
        (void)claw_im_session_clear_session_input(handle->session, event->session_id);
        break;
    case CLAW_AGENT_EVENT_KIND_CLOSED:
        (void)claw_im_session_mark_closed(handle->session, event->session_id);
        break;
    default:
        break;
    }
    claw_im_catalog_notify(handle->catalog);
    return false;
}

static esp_err_t im_host_create_objects(claw_im_host_handle_t handle, const claw_im_host_config_t *config)
{
    const claw_im_catalog_config_t catalog = {
        .path = config->catalog_path, .agent = config->agent, .publish_input = im_host_publish_web, .publish_ctx = handle
    };
    ESP_RETURN_ON_ERROR(claw_im_catalog_create(&catalog, &handle->catalog), TAG, "Create IM catalog");

    const claw_im_session_config_t session = {.agent = config->agent,
                                              .catalog = handle->catalog,
                                              .bindings_namespace = IM_HOST_BINDINGS_NAMESPACE,
                                              .publish = im_host_publish,
                                              .publish_ctx = handle
                                             };
    ESP_RETURN_ON_ERROR(claw_im_session_create(&session, &handle->session), TAG, "Create IM session");
    ESP_RETURN_ON_ERROR(agent_host_add_observer(handle->agent, im_host_observe_agent, handle), TAG,
                        "Observe Agent Sessions");
    handle->observing = true;

    claw_im_gateway_config_t gateway = config->gateway;
    gateway.inbound_handler = config->publish ? im_host_inbound : NULL;
    gateway.inbound_user_ctx = handle;
    ESP_RETURN_ON_ERROR(claw_im_gateway_create(&gateway, &handle->gateway), TAG, "Create IM gateway");
#if CONFIG_CLAW_IM_LOCAL
    ESP_RETURN_ON_ERROR(claw_im_local_create(&(claw_im_local_config_t) {
        .gateway = handle->gateway, .log_messages = true
    },
    &handle->local),
    TAG, "Create local IM");
    ESP_RETURN_ON_ERROR(claw_im_local_start(handle->local), TAG, "Start local IM");
#endif
#if CONFIG_CLAW_IM_WECHAT
    ESP_RETURN_ON_ERROR(claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t) {
        0
    }, &handle->wechat_qr), TAG,
    "Create WeChat QR login");
#endif
    return ESP_OK;
}

esp_err_t claw_im_host_create(const claw_im_host_config_t *config, claw_im_host_handle_t *ret_handle)
{
    ESP_RETURN_ON_FALSE(config && config->agent && config->catalog_path && config->attachment_root &&
                        config->attachment_root[0] && config->max_inbound_file_bytes && ret_handle,
                        ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
    ESP_RETURN_ON_FALSE(strlen(config->attachment_root) < CLAW_IM_PATH_BYTES, ESP_ERR_INVALID_SIZE, TAG,
                        "attachment root too long");
    *ret_handle = NULL;
    claw_im_host_handle_t handle = calloc(1, sizeof(*handle));
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_NO_MEM, TAG, "no memory for IM host");
    handle->agent = config->agent;
    handle->publish = config->publish;
    handle->publish_ctx = config->publish_ctx;
    handle->max_inbound_file_bytes = config->max_inbound_file_bytes;
    strlcpy(handle->attachment_root, config->attachment_root, sizeof(handle->attachment_root));
    esp_err_t err = im_host_create_objects(handle, config);
    if (err != ESP_OK) {
        // Retain the complete owner if cleanup cannot quiesce a borrowed callback.
        esp_err_t cleanup = claw_im_host_stop(handle, 0);
        if (cleanup == ESP_OK) {
            cleanup = claw_im_host_delete(handle);
        }
        if (cleanup != ESP_OK) {
            ESP_LOGE(TAG, "cleanup after failed create retained objects: %s", esp_err_to_name(cleanup));
            *ret_handle = handle;
            return cleanup;
        }
        return err;
    }
    *ret_handle = handle;
    return ESP_OK;
}

#if CONFIG_CLAW_IM_TG
static esp_err_t start_telegram(claw_im_host_handle_t handle, const telegram_settings_t *settings)
{
    esp_err_t err;
    if (!handle->tg) {
        const claw_im_tg_config_t tg = {.gateway = handle->gateway,
                                        .bot_token = settings->tg_bot_token,
                                        .storage_root_dir = handle->attachment_root,
                                        .max_inbound_file_bytes = handle->max_inbound_file_bytes,
                                        .enable_inbound_attachments = true
                                       };
        err = claw_im_tg_create(&tg, &handle->tg);
    } else {
        err = claw_im_tg_stop(handle->tg, IM_HOST_RECONFIGURE_MS);
        if (err == ESP_OK) {
            err = claw_im_tg_set_token(handle->tg, settings->tg_bot_token);
        }
    }
    return err == ESP_OK ? claw_im_tg_start(handle->tg) : err;
}
#endif

esp_err_t claw_im_host_apply_telegram(claw_im_host_handle_t handle, const telegram_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
#if CONFIG_CLAW_IM_TG
    ESP_RETURN_ON_ERROR(settings_schema_validate(&telegram_settings_schema, settings, NULL), TAG, "invalid Telegram settings");
    if (strcmp(settings->telegram_enabled, "true") == 0 && settings->tg_bot_token[0]) {
        return start_telegram(handle, settings);
    }
    if (!handle->tg) {
        return ESP_OK;
    }
    esp_err_t err = claw_im_tg_stop(handle->tg, IM_HOST_RECONFIGURE_MS);
    if (err == ESP_OK) {
        err = claw_im_tg_delete(handle->tg);
    }
    if (err == ESP_OK) {
        handle->tg = NULL;
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if CONFIG_CLAW_IM_QQ
static esp_err_t start_qq(claw_im_host_handle_t handle, const qq_settings_t *settings, int type)
{
    esp_err_t err;
    if (!handle->qq) {
        const claw_im_qq_config_t qq = {.gateway = handle->gateway,
                                        .app_id = settings->qq_app_id,
                                        .app_secret = settings->qq_app_secret,
                                        .storage_root_dir = handle->attachment_root,
                                        .max_inbound_file_bytes = handle->max_inbound_file_bytes,
                                        .enable_inbound_attachments = true,
                                        .message_type = type
                                       };
        err = claw_im_qq_create(&qq, &handle->qq);
    } else {
        err = claw_im_qq_stop(handle->qq, IM_HOST_RECONFIGURE_MS);
        if (err == ESP_OK) {
            err = claw_im_qq_set_credentials(handle->qq, settings->qq_app_id, settings->qq_app_secret, type);
        }
    }
    return err == ESP_OK ? claw_im_qq_start(handle->qq) : err;
}
#endif

esp_err_t claw_im_host_apply_qq(claw_im_host_handle_t handle, const qq_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
#if CONFIG_CLAW_IM_QQ
    ESP_RETURN_ON_ERROR(settings_schema_validate(&qq_settings_schema, settings, NULL), TAG, "invalid QQ settings");
    if (strcmp(settings->qq_enabled, "true") == 0 && settings->qq_app_id[0] && settings->qq_app_secret[0]) {
        int type = 0;
        if (settings->qq_msg_type[0] && strcmp(settings->qq_msg_type, "0")) {
            ESP_RETURN_ON_FALSE(strcmp(settings->qq_msg_type, "2") == 0, ESP_ERR_INVALID_ARG, TAG, "invalid QQ message type");
            type = 2;
        }
        return start_qq(handle, settings, type);
    }
    if (!handle->qq) {
        return ESP_OK;
    }
    esp_err_t err = claw_im_qq_stop(handle->qq, IM_HOST_RECONFIGURE_MS);
    if (err == ESP_OK) {
        err = claw_im_qq_delete(handle->qq);
    }
    if (err == ESP_OK) {
        handle->qq = NULL;
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if CONFIG_CLAW_IM_FEISHU
static esp_err_t start_feishu(claw_im_host_handle_t handle, const feishu_settings_t *settings)
{
    esp_err_t err;
    if (!handle->feishu) {
        const claw_im_feishu_config_t feishu = {.gateway = handle->gateway,
                                                .app_id = settings->feishu_app_id,
                                                .app_secret = settings->feishu_app_secret,
                                                .storage_root_dir = handle->attachment_root,
                                                .max_inbound_file_bytes = handle->max_inbound_file_bytes,
                                                .enable_inbound_attachments = true
                                               };
        err = claw_im_feishu_create(&feishu, &handle->feishu);
    } else {
        err = claw_im_feishu_stop(handle->feishu, IM_HOST_RECONFIGURE_MS);
        if (err == ESP_OK) {
            err = claw_im_feishu_set_credentials(handle->feishu, settings->feishu_app_id, settings->feishu_app_secret);
        }
    }
    return err == ESP_OK ? claw_im_feishu_start(handle->feishu) : err;
}
#endif

esp_err_t claw_im_host_apply_feishu(claw_im_host_handle_t handle, const feishu_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
#if CONFIG_CLAW_IM_FEISHU
    ESP_RETURN_ON_ERROR(settings_schema_validate(&feishu_settings_schema, settings, NULL), TAG, "invalid Feishu settings");
    if (strcmp(settings->feishu_enabled, "true") == 0 && settings->feishu_app_id[0] && settings->feishu_app_secret[0]) {
        return start_feishu(handle, settings);
    }
    if (!handle->feishu) {
        return ESP_OK;
    }
    esp_err_t err = claw_im_feishu_stop(handle->feishu, IM_HOST_RECONFIGURE_MS);
    if (err == ESP_OK) {
        err = claw_im_feishu_delete(handle->feishu);
    }
    if (err == ESP_OK) {
        handle->feishu = NULL;
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

#if CONFIG_CLAW_IM_WECHAT
static esp_err_t start_wechat(claw_im_host_handle_t handle, const wechat_settings_t *settings)
{
    const claw_im_wechat_client_config_t client = {.token = settings->wechat_token,
                                                   .base_url = settings->wechat_base_url,
                                                   .cdn_base_url = settings->wechat_cdn_base_url
                                                  };
    esp_err_t err;
    if (!handle->wechat) {
        const claw_im_wechat_config_t wechat = {.gateway = handle->gateway,
                                                .client = &client,
                                                .storage_root_dir = handle->attachment_root,
                                                .max_inbound_file_bytes = handle->max_inbound_file_bytes,
                                                .enable_inbound_attachments = true
                                               };
        err = claw_im_wechat_create(&wechat, &handle->wechat);
    } else {
        err = claw_im_wechat_stop(handle->wechat, IM_HOST_RECONFIGURE_MS);
        if (err == ESP_OK) {
            err = claw_im_wechat_set_client(handle->wechat, &client);
        }
    }
    return err == ESP_OK ? claw_im_wechat_start(handle->wechat) : err;
}
#endif

esp_err_t claw_im_host_apply_wechat(claw_im_host_handle_t handle, const wechat_settings_t *settings)
{
    ESP_RETURN_ON_FALSE(handle && settings, ESP_ERR_INVALID_ARG, TAG, "invalid arguments");
#if CONFIG_CLAW_IM_WECHAT
    ESP_RETURN_ON_ERROR(settings_schema_validate(&wechat_settings_schema, settings, NULL), TAG, "invalid WeChat settings");
    if (strcmp(settings->wechat_enabled, "true") == 0 && settings->wechat_token[0]) {
        return start_wechat(handle, settings);
    }
    if (!handle->wechat) {
        return ESP_OK;
    }
    esp_err_t err = claw_im_wechat_stop(handle->wechat, IM_HOST_RECONFIGURE_MS);
    if (err == ESP_OK) {
        err = claw_im_wechat_delete(handle->wechat);
    }
    if (err == ESP_OK) {
        handle->wechat = NULL;
    }
    return err;
#else
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

claw_im_gateway_handle_t claw_im_host_get_gateway(claw_im_host_handle_t handle)
{
    return handle ? handle->gateway : NULL;
}

claw_im_local_handle_t claw_im_host_get_local(claw_im_host_handle_t handle)
{
    return handle ? handle->local : NULL;
}

claw_im_wechat_qr_handle_t claw_im_host_get_wechat_qr(claw_im_host_handle_t handle)
{
    return handle ? handle->wechat_qr : NULL;
}

claw_im_session_handle_t claw_im_host_get_session(claw_im_host_handle_t handle)
{
    return handle ? handle->session : NULL;
}

claw_im_catalog_handle_t claw_im_host_get_catalog(claw_im_host_handle_t handle)
{
    return handle ? handle->catalog : NULL;
}

esp_err_t claw_im_host_record_delivery(claw_im_host_handle_t handle, uint32_t session_id, uint32_t request_id,
                                       bool processed)
{
    ESP_RETURN_ON_FALSE(handle && session_id, ESP_ERR_INVALID_ARG, TAG, "invalid delivery");
    if (!processed && request_id) {
        (void)claw_im_session_clear_input_request(handle->session, session_id, request_id);
    }
    esp_err_t err = claw_im_catalog_set_delivery(handle->catalog, session_id, processed ? "processed" : "failed");
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Cannot save delivery status: %s", esp_err_to_name(err));
    }
    return err;
}

esp_err_t claw_im_host_stop(claw_im_host_handle_t handle, uint32_t timeout_ms)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    const claw_im_gateway_control_t wait = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
#if CONFIG_CLAW_IM_WECHAT
    if (handle->wechat) {
        ESP_RETURN_ON_ERROR(claw_im_wechat_stop(handle->wechat, claw_im_gateway_remaining_ms(&wait, timeout_ms)), TAG,
                            "Stop WeChat");
    }
    if (handle->wechat_qr) {
        ESP_RETURN_ON_ERROR(claw_im_wechat_qr_stop(handle->wechat_qr, claw_im_gateway_remaining_ms(&wait, timeout_ms)),
                            TAG, "Stop WeChat QR login");
    }
#endif
#if CONFIG_CLAW_IM_FEISHU
    if (handle->feishu) {
        ESP_RETURN_ON_ERROR(claw_im_feishu_stop(handle->feishu, claw_im_gateway_remaining_ms(&wait, timeout_ms)), TAG,
                            "Stop Feishu");
    }
#endif
#if CONFIG_CLAW_IM_QQ
    if (handle->qq) {
        ESP_RETURN_ON_ERROR(claw_im_qq_stop(handle->qq, claw_im_gateway_remaining_ms(&wait, timeout_ms)), TAG, "Stop QQ");
    }
#endif
#if CONFIG_CLAW_IM_TG
    if (handle->tg) {
        ESP_RETURN_ON_ERROR(claw_im_tg_stop(handle->tg, claw_im_gateway_remaining_ms(&wait, timeout_ms)), TAG,
                            "Stop Telegram");
    }
#endif
    if (handle->local) {
        ESP_RETURN_ON_ERROR(claw_im_local_stop(handle->local, claw_im_gateway_remaining_ms(&wait, timeout_ms)), TAG,
                            "Stop local IM");
    }
    return handle->gateway ? claw_im_gateway_stop(handle->gateway, claw_im_gateway_remaining_ms(&wait, timeout_ms))
           : ESP_OK;
}

esp_err_t claw_im_host_delete(claw_im_host_handle_t handle)
{
    ESP_RETURN_ON_FALSE(handle, ESP_ERR_INVALID_ARG, TAG, "invalid handle");
    if (handle->observing) {
        ESP_RETURN_ON_ERROR(agent_host_remove_observer(handle->agent, im_host_observe_agent, handle), TAG,
                            "Stop observing Agent Sessions");
        handle->observing = false;
    }
#if CONFIG_CLAW_IM_WECHAT
    ESP_RETURN_ON_ERROR(claw_im_wechat_delete(handle->wechat), TAG, "Delete WeChat");
    handle->wechat = NULL;
    ESP_RETURN_ON_ERROR(claw_im_wechat_qr_delete(handle->wechat_qr), TAG, "Delete WeChat QR login");
    handle->wechat_qr = NULL;
#endif
#if CONFIG_CLAW_IM_FEISHU
    ESP_RETURN_ON_ERROR(claw_im_feishu_delete(handle->feishu), TAG, "Delete Feishu");
    handle->feishu = NULL;
#endif
#if CONFIG_CLAW_IM_QQ
    ESP_RETURN_ON_ERROR(claw_im_qq_delete(handle->qq), TAG, "Delete QQ");
    handle->qq = NULL;
#endif
#if CONFIG_CLAW_IM_TG
    ESP_RETURN_ON_ERROR(claw_im_tg_delete(handle->tg), TAG, "Delete Telegram");
    handle->tg = NULL;
#endif
    ESP_RETURN_ON_ERROR(claw_im_local_delete(handle->local), TAG, "Delete local IM");
    handle->local = NULL;
    if (handle->gateway) {
        ESP_RETURN_ON_ERROR(claw_im_gateway_delete(handle->gateway), TAG, "Delete IM gateway");
        handle->gateway = NULL;
    }
    if (handle->session) {
        ESP_RETURN_ON_ERROR(claw_im_session_delete(handle->session), TAG, "Delete IM session");
        handle->session = NULL;
    }
    if (handle->catalog) {
        ESP_RETURN_ON_ERROR(claw_im_catalog_delete(handle->catalog), TAG, "Delete IM catalog");
        handle->catalog = NULL;
    }
    free(handle);
    return ESP_OK;
}
