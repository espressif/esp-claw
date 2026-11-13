// Application-owned IM gateway, plus the temporary old-router tool adapter.
#include "app_im_gateway.h"
#include <stdio.h>
#include <ctype.h>
#include "esp_timer.h"
#include <string.h>
#include "cJSON.h"
#include "claw_cap.h"
#include "sdkconfig.h"
#if CONFIG_APP_CLAW_IM_TG
#include "claw_im_tg.h"
static claw_im_tg_handle_t s_tg;
#endif
#if CONFIG_APP_CLAW_IM_QQ
#include "claw_im_qq.h"
static claw_im_qq_handle_t s_qq;
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
#include "claw_im_feishu.h"
static claw_im_feishu_handle_t s_feishu;
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
#include "claw_im_wechat.h"
static claw_im_wechat_qr_handle_t s_wechat_qr;
static claw_im_wechat_handle_t s_wechat;
#endif
static claw_im_gateway_handle_t s_gateway;
static claw_im_local_handle_t s_local;
claw_im_local_handle_t app_im_local_get(void)
{
    return s_local;
}
claw_im_gateway_handle_t app_im_gateway_get(void)
{
    return s_gateway;
}
claw_im_wechat_qr_handle_t app_im_wechat_qr_get(void)
{
#if CONFIG_APP_CLAW_IM_WECHAT
    return s_wechat_qr;
#else
    return NULL;
#endif
}
esp_err_t app_im_gateway_create(claw_im_gateway_inbound_handler_fn inbound, void *ctx)
{
    if (s_gateway)
        return ESP_ERR_INVALID_STATE;
    const claw_im_gateway_config_t config = {.inbound_handler = inbound, .inbound_user_ctx = ctx};
    esp_err_t err = claw_im_gateway_create(&config, &s_gateway);
    if (err != ESP_OK)
        return err;
#if CONFIG_APP_CLAW_IM_LOCAL
    err = claw_im_local_create(&(claw_im_local_config_t){.gateway = s_gateway, .log_messages = true}, &s_local);
    if (err == ESP_OK)
        err = claw_im_local_start(s_local);
    if (err != ESP_OK) {
        // Retain the complete owner if cleanup cannot quiesce a borrowed callback.
        esp_err_t cleanup = app_im_gateway_stop(0);
        if (cleanup == ESP_OK)
            cleanup = app_im_gateway_delete();
        return cleanup == ESP_OK ? err : cleanup;
    }
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
    err = claw_im_wechat_qr_create(&(claw_im_wechat_qr_config_t){0}, &s_wechat_qr);
    if (err != ESP_OK) {
        esp_err_t cleanup = app_im_gateway_stop(0);
        if (cleanup == ESP_OK)
            cleanup = app_im_gateway_delete();
        return cleanup == ESP_OK ? err : cleanup;
    }
#endif
    return ESP_OK;
}
#if CONFIG_APP_CLAW_IM_TG || CONFIG_APP_CLAW_IM_QQ || CONFIG_APP_CLAW_IM_FEISHU || CONFIG_APP_CLAW_IM_WECHAT
// Temporary persisted whitelist reader; removed by the offline service-config migration.
static bool legacy_backend_enabled(const char *list, const char *id)
{
    const char *p = list;
    while (*p && isspace((unsigned char)*p))
        ++p;
    if (!*p)
        return true;
    while (*p) {
        const char *end = strchr(p, ',');
        if (!end)
            end = p + strlen(p);
        const char *last = end;
        while (last > p && isspace((unsigned char)last[-1]))
            --last;
        while (p < last && isspace((unsigned char)*p))
            ++p;
        if ((size_t)(last - p) == strlen(id) && !memcmp(p, id, last - p))
            return true;
        p = *end ? end + 1 : end;
    }
    return false;
}
#endif
#if CONFIG_APP_CLAW_IM_TG
static esp_err_t configure_tg(const app_claw_config_t *config, const char *root)
{
    esp_err_t err;
    if (!s_tg) {
        const claw_im_tg_config_t tg = {.gateway = s_gateway,
                                        .bot_token = config->tg_bot_token,
                                        .storage_root_dir = root,
                                        .max_inbound_file_bytes = 2 * 1024 * 1024,
                                        .enable_inbound_attachments = true};
        err = claw_im_tg_create(&tg, &s_tg);
    } else {
        err = claw_im_tg_stop(s_tg, 5000);
        if (err == ESP_OK)
            err = claw_im_tg_set_token(s_tg, config->tg_bot_token);
    }
    if (err == ESP_OK && config->tg_bot_token[0] && legacy_backend_enabled(config->enabled_cap_groups, "cap_im_tg"))
        err = claw_im_tg_start(s_tg);
    return err;
}
#endif
#if CONFIG_APP_CLAW_IM_QQ
static esp_err_t configure_qq(const app_claw_config_t *config, const char *root)
{
    int type = 0;
    if (config->qq_msg_type[0] && strcmp(config->qq_msg_type, "0")) {
        if (strcmp(config->qq_msg_type, "2"))
            return ESP_ERR_INVALID_ARG;
        type = 2;
    }
    esp_err_t err;
    if (!s_qq) {
        const claw_im_qq_config_t qq = {.gateway = s_gateway,
                                        .app_id = config->qq_app_id,
                                        .app_secret = config->qq_app_secret,
                                        .storage_root_dir = root,
                                        .max_inbound_file_bytes = 2 * 1024 * 1024,
                                        .enable_inbound_attachments = true,
                                        .message_type = type};
        err = claw_im_qq_create(&qq, &s_qq);
    } else {
        err = claw_im_qq_stop(s_qq, 5000);
        if (err == ESP_OK)
            err = claw_im_qq_set_credentials(s_qq, config->qq_app_id, config->qq_app_secret, type);
    }
    if (err == ESP_OK && config->qq_app_id[0] && config->qq_app_secret[0] &&
        legacy_backend_enabled(config->enabled_cap_groups, "cap_im_qq"))
        err = claw_im_qq_start(s_qq);
    return err;
}
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
static esp_err_t configure_feishu(const app_claw_config_t *config, const char *root)
{
    esp_err_t err;
    if (!s_feishu) {
        const claw_im_feishu_config_t feishu = {.gateway = s_gateway,
                                                .app_id = config->feishu_app_id,
                                                .app_secret = config->feishu_app_secret,
                                                .storage_root_dir = root,
                                                .max_inbound_file_bytes = 2 * 1024 * 1024,
                                                .enable_inbound_attachments = true};
        err = claw_im_feishu_create(&feishu, &s_feishu);
    } else {
        err = claw_im_feishu_stop(s_feishu, 5000);
        if (err == ESP_OK)
            err = claw_im_feishu_set_credentials(s_feishu, config->feishu_app_id, config->feishu_app_secret);
    }
    if (err == ESP_OK && config->feishu_app_id[0] && config->feishu_app_secret[0] &&
        legacy_backend_enabled(config->enabled_cap_groups, "cap_im_feishu"))
        err = claw_im_feishu_start(s_feishu);
    return err;
}
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
static esp_err_t configure_wechat(const app_claw_config_t *config, const char *root)
{
    const claw_im_wechat_client_config_t client = {.token = config->wechat_token,
                                                   .base_url = config->wechat_base_url,
                                                   .cdn_base_url = config->wechat_cdn_base_url};
    esp_err_t err;
    if (!s_wechat) {
        err = claw_im_wechat_create(&(claw_im_wechat_config_t){.gateway = s_gateway,
                                                               .client = &client,
                                                               .storage_root_dir = root,
                                                               .max_inbound_file_bytes = 2 * 1024 * 1024,
                                                               .enable_inbound_attachments = true},
                                    &s_wechat);
    } else {
        err = claw_im_wechat_stop(s_wechat, 5000);
        if (err == ESP_OK)
            err = claw_im_wechat_set_client(s_wechat, &client);
    }
    if (err == ESP_OK && config->wechat_token[0] && legacy_backend_enabled(config->enabled_cap_groups, "cap_im_wechat"))
        err = claw_im_wechat_start(s_wechat);
    return err;
}
#endif
esp_err_t app_im_gateway_configure(const app_claw_config_t *config, const char *root)
{
    if (!config || !s_gateway)
        return ESP_ERR_INVALID_ARG;
    (void)root;
    esp_err_t err = ESP_OK;
#if CONFIG_APP_CLAW_IM_TG
    err = configure_tg(config, root);
#endif
#if CONFIG_APP_CLAW_IM_QQ
    if (err == ESP_OK)
        err = configure_qq(config, root);
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    if (err == ESP_OK)
        err = configure_feishu(config, root);
#endif
#if CONFIG_APP_CLAW_IM_WECHAT
    if (err == ESP_OK)
        err = configure_wechat(config, root);
#endif
    return err;
}
esp_err_t app_im_gateway_stop(uint32_t timeout_ms)
{
    const claw_im_gateway_control_t wait = {.deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    esp_err_t err = ESP_OK;
#if CONFIG_APP_CLAW_IM_WECHAT
    if (s_wechat)
        err = claw_im_wechat_stop(s_wechat, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
    if (s_wechat_qr)
        err = claw_im_wechat_qr_stop(s_wechat_qr, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    if (s_feishu)
        err = claw_im_feishu_stop(s_feishu, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
#if CONFIG_APP_CLAW_IM_QQ
    if (s_qq)
        err = claw_im_qq_stop(s_qq, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
#if CONFIG_APP_CLAW_IM_TG
    if (s_tg)
        err = claw_im_tg_stop(s_tg, claw_im_gateway_remaining_ms(&wait, timeout_ms));
    if (err != ESP_OK)
        return err;
#endif
    err = s_local ? claw_im_local_stop(s_local, claw_im_gateway_remaining_ms(&wait, timeout_ms)) : ESP_OK;
    if (err != ESP_OK)
        return err;
    return s_gateway ? claw_im_gateway_stop(s_gateway, claw_im_gateway_remaining_ms(&wait, timeout_ms)) : ESP_OK;
}
esp_err_t app_im_gateway_delete(void)
{
    esp_err_t err = ESP_OK;
#if CONFIG_APP_CLAW_IM_WECHAT
    err = claw_im_wechat_delete(s_wechat);
    if (err != ESP_OK)
        return err;
    s_wechat = NULL;
    err = claw_im_wechat_qr_delete(s_wechat_qr);
    if (err != ESP_OK)
        return err;
    s_wechat_qr = NULL;
#endif
#if CONFIG_APP_CLAW_IM_FEISHU
    err = claw_im_feishu_delete(s_feishu);
    if (err != ESP_OK)
        return err;
    s_feishu = NULL;
#endif
#if CONFIG_APP_CLAW_IM_QQ
    err = claw_im_qq_delete(s_qq);
    if (err != ESP_OK)
        return err;
    s_qq = NULL;
#endif
#if CONFIG_APP_CLAW_IM_TG
    err = claw_im_tg_delete(s_tg);
    if (err != ESP_OK)
        return err;
    s_tg = NULL;
#endif
    err = claw_im_local_delete(s_local);
    if (err != ESP_OK)
        return err;
    s_local = NULL;
    err = claw_im_gateway_delete(s_gateway);
    if (err == ESP_OK)
        s_gateway = NULL;
    return err;
}

static const char *claw_im_gateway_json_string(cJSON *root, const char *key)
{
    cJSON *item = cJSON_GetObjectItem(root, key);

    return cJSON_IsString(item) && item->valuestring && item->valuestring[0] ? item->valuestring : NULL;
}

static const char *claw_im_gateway_resolve_channel(cJSON *root, const claw_cap_call_context_t *ctx)
{
    const char *value;

    if (ctx && ctx->target_channel && ctx->target_channel[0]) {
        return ctx->target_channel;
    }
    value = claw_im_gateway_json_string(root, "channel");
    if (value) {
        return value;
    }
    return ctx && ctx->channel && ctx->channel[0] ? ctx->channel : NULL;
}

static const char *claw_im_gateway_resolve_chat_id(cJSON *root, const claw_cap_call_context_t *ctx)
{
    const char *value;

    if (ctx && ctx->target_chat_id && ctx->target_chat_id[0]) {
        return ctx->target_chat_id;
    }
    value = claw_im_gateway_json_string(root, "chat_id");
    if (value) {
        return value;
    }
    return ctx && ctx->chat_id && ctx->chat_id[0] ? ctx->chat_id : NULL;
}

static esp_err_t claw_im_gateway_send_message_execute(const char *input_json, const claw_cap_call_context_t *ctx,
                                                      char *output, size_t output_size)
{
    cJSON *root = cJSON_Parse(input_json ? input_json : "{}");
    claw_im_gateway_message_t message = {0};
    esp_err_t err;

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"invalid json\"}");
        return ESP_ERR_INVALID_ARG;
    }

    message.channel = claw_im_gateway_resolve_channel(root, ctx);
    message.chat_id = claw_im_gateway_resolve_chat_id(root, ctx);
    message.message = claw_im_gateway_json_string(root, "message");
    message.message_id = claw_im_gateway_json_string(root, "message_id");
    message.event_type = claw_im_gateway_json_string(root, "event_type");
    message.link_url = claw_im_gateway_json_string(root, "link_url");
    message.link_label = claw_im_gateway_json_string(root, "link_label");

    err = claw_im_gateway_send_message(s_gateway, &message);
    if (err == ESP_OK) {
        snprintf(output, output_size, "{\"ok\":true}");
    } else {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"%s\"}", esp_err_to_name(err));
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t claw_im_gateway_send_media_execute(const char *input_json, const claw_cap_call_context_t *ctx,
                                                    char *output, size_t output_size, bool image)
{
    cJSON *root = cJSON_Parse(input_json ? input_json : "{}");
    claw_im_gateway_media_t media = {0};
    esp_err_t err;

    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"invalid json\"}");
        return ESP_ERR_INVALID_ARG;
    }

    media.channel = claw_im_gateway_resolve_channel(root, ctx);
    media.chat_id = claw_im_gateway_resolve_chat_id(root, ctx);
    media.path = claw_im_gateway_json_string(root, "path");
    media.caption = claw_im_gateway_json_string(root, "caption");

    err = image ? claw_im_gateway_send_image(s_gateway, &media) : claw_im_gateway_send_file(s_gateway, &media);
    if (err == ESP_OK) {
        snprintf(output, output_size, "{\"ok\":true}");
    } else {
        snprintf(output, output_size, "{\"ok\":false,\"error\":\"%s\"}", esp_err_to_name(err));
    }
    cJSON_Delete(root);
    return err;
}

static esp_err_t claw_im_gateway_send_image_execute(const char *input_json, const claw_cap_call_context_t *ctx,
                                                    char *output, size_t output_size)
{
    return claw_im_gateway_send_media_execute(input_json, ctx, output, output_size, true);
}

static esp_err_t claw_im_gateway_send_file_execute(const char *input_json, const claw_cap_call_context_t *ctx,
                                                   char *output, size_t output_size)
{
    return claw_im_gateway_send_media_execute(input_json, ctx, output, output_size, false);
}

static const claw_cap_descriptor_t s_im_gateway_descriptors[] = {
    {
        .id = "send_message",
        .name = "send_message",
        .family = "im",
        .description = "Send a text message through the IM Gateway selected by channel and chat_id.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json = "{\"type\":\"object\",\"properties\":{\"channel\":{\"type\":\"string\"},\"chat_id\":{"
                             "\"type\":\"string\"},\"message\":{\"type\":\"string\"},\"message_id\":{\"type\":"
                             "\"string\"},\"event_type\":{\"type\":\"string\"},\"link_url\":{\"type\":\"string\"},"
                             "\"link_label\":{\"type\":\"string\"}},\"required\":[\"message\"]}",
        .execute = claw_im_gateway_send_message_execute,
    },
    {
        .id = "send_image",
        .name = "send_image",
        .family = "im",
        .description = "Send a local image through the IM Gateway selected by channel and chat_id.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
            "{\"type\":\"object\",\"properties\":{\"channel\":{\"type\":\"string\"},\"chat_id\":{\"type\":\"string\"},"
            "\"path\":{\"type\":\"string\"},\"caption\":{\"type\":\"string\"}},\"required\":[\"path\"]}",
        .execute = claw_im_gateway_send_image_execute,
    },
    {
        .id = "send_file",
        .name = "send_file",
        .family = "im",
        .description = "Send a local file through the IM Gateway selected by channel and chat_id.",
        .kind = CLAW_CAP_KIND_CALLABLE,
        .cap_flags = CLAW_CAP_FLAG_CALLABLE_BY_LLM,
        .input_schema_json =
            "{\"type\":\"object\",\"properties\":{\"channel\":{\"type\":\"string\"},\"chat_id\":{\"type\":\"string\"},"
            "\"path\":{\"type\":\"string\"},\"caption\":{\"type\":\"string\"}},\"required\":[\"path\"]}",
        .execute = claw_im_gateway_send_file_execute,
    },
};

static const claw_cap_group_t s_im_gateway_group = {
    .group_id = "cap_im_gateway",
    .descriptors = s_im_gateway_descriptors,
    .descriptor_count = sizeof(s_im_gateway_descriptors) / sizeof(s_im_gateway_descriptors[0]),
};

esp_err_t app_im_gateway_register_legacy_tools(void)
{
    if (!s_gateway)
        return ESP_ERR_INVALID_STATE;
    if (claw_cap_group_exists(s_im_gateway_group.group_id)) {
        return ESP_OK;
    }
    return claw_cap_register_group(&s_im_gateway_group);
}
