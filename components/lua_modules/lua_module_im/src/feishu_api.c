/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
// Immutable credentials and mutex-owned token cache; each request has its own HTTP owner.
#include "feishu_api_internal.h"
#include "claw_utils_string.h"
#include "esp_timer.h"
#include "freertos/task.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static bool stopped(void *ctx)
{
    feishu_api_control_t *c = ctx;
    return (c->owner->stop_requested && c->owner->stop_requested(c->owner->stop_ctx)) ||
           (c->parent && c->parent->stop_requested && c->parent->stop_requested(c->parent->ctx));
}

void feishu_api_control_init(feishu_api_control_t *out, claw_im_feishu_api_handle_t h,
                             const claw_im_gateway_control_t *parent, uint32_t timeout_ms)
{
    out->owner = h;
    out->parent = parent;
    out->control = (claw_im_gateway_control_t) {
        .stop_requested = stopped, .ctx = out, .deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000
    };
    if (parent && parent->deadline_us > 0 && parent->deadline_us < out->control.deadline_us) {
        out->control.deadline_us = parent->deadline_us;
    }
}

esp_err_t claw_im_feishu_api_create(const claw_im_feishu_api_config_t *c, claw_im_feishu_api_handle_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!c || !c->app_id || !c->app_secret || strlen(c->app_id) >= FEISHU_APP_ID_BYTES ||
            strlen(c->app_secret) >= FEISHU_APP_SECRET_BYTES) {
        return ESP_ERR_INVALID_ARG;
    }
    claw_im_feishu_api_handle_t h = calloc(1, sizeof(*h));
    if (!h) {
        return ESP_ERR_NO_MEM;
    }
    h->auth_mutex = xSemaphoreCreateMutex();
    if (!h->auth_mutex) {
        free(h);
        return ESP_ERR_NO_MEM;
    }
    strcpy(h->app_id, c->app_id);
    strcpy(h->secret, c->app_secret);
    h->stop_requested = c->stop_requested;
    h->stop_ctx = c->stop_ctx;
    atomic_init(&h->refresh, false);
    *out = h;
    return ESP_OK;
}

esp_err_t claw_im_feishu_api_delete(claw_im_feishu_api_handle_t h)
{
    if (h) {
        vSemaphoreDelete(h->auth_mutex);
        free(h);
    }
    return ESP_OK;
}

esp_err_t feishu_api_check_result(claw_im_feishu_api_handle_t h, im_http_handle_t http, cJSON *root)
{
    cJSON *code = cJSON_GetObjectItemCaseSensitive(root, "code");
    // Invalid tenant access token: invalidate the next operation, without replaying this one.
    if (im_http_status(http) == 401 || (cJSON_IsNumber(code) && code->valuedouble == FEISHU_TOKEN_INVALID)) {
        atomic_store(&h->refresh, true);
    }
    return cJSON_IsNumber(code) && code->valuedouble == 0 ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

esp_err_t feishu_api_get_auth(claw_im_feishu_api_handle_t h, const claw_im_gateway_control_t *control, char **out)
{
    *out = NULL;
    if (!h->app_id[0] || !h->secret[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err;
    while (true) {
        if ((err = claw_im_gateway_check_control(control)) != ESP_OK) {
            return err;
        }
        if (xSemaphoreTake(h->auth_mutex, pdMS_TO_TICKS(10)) == pdTRUE) {
            break;
        }
    }
    if (atomic_exchange(&h->refresh, false) || !h->token[0] || h->expires <= esp_timer_get_time()) {
        h->token[0] = 0;
        cJSON *body = cJSON_CreateObject(), *root = NULL;
        im_http_handle_t http = NULL;
        if (!body || !cJSON_AddStringToObject(body, "app_id", h->app_id) ||
                !cJSON_AddStringToObject(body, "app_secret", h->secret)) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = im_http_create(&(im_http_config_t) {
                .url = FEISHU_API_BASE "/auth/v3/tenant_access_token/internal",
                .method = HTTP_METHOD_POST,
                .control = control
            },
            &http);
        }
        if (err == ESP_OK) {
            err = im_http_request(http, body, &root);
        }
        if (err == ESP_OK) {
            err = feishu_api_check_result(h, http, root);
        }
        if (err == ESP_OK) {
            const char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "tenant_access_token"));
            cJSON *expires = cJSON_GetObjectItemCaseSensitive(root, "expire");
            if (!token || !*token || strlen(token) >= sizeof(h->token) || !cJSON_IsNumber(expires) ||
                    !isfinite(expires->valuedouble) || expires->valuedouble < 1 ||
                    expires->valuedouble > FEISHU_TOKEN_MAX_SECONDS || floor(expires->valuedouble) != expires->valuedouble) {
                err = ESP_ERR_INVALID_RESPONSE;
            }
            if (err == ESP_OK) {
                for (const unsigned char *p = (const unsigned char *)token; *p; p++) {
                    if (*p <= 32 || *p >= 127) {
                        err = ESP_ERR_INVALID_RESPONSE;
                    }
                }
            }
            if (err == ESP_OK) {
                unsigned seconds = (unsigned)expires->valuedouble, margin = seconds / 10;
                if (margin > 60) {
                    margin = 60;
                }
                strcpy(h->token, token);
                h->expires = esp_timer_get_time() + (int64_t)(seconds - margin) * 1000000;
            }
        }
        cJSON_Delete(body);
        cJSON_Delete(root);
        im_http_delete(http);
    }
    if (err == ESP_OK) {
        *out = claw_utils_string_dup_printf("Bearer %s", h->token);
        if (!*out) {
            err = ESP_ERR_NO_MEM;
        }
    }
    xSemaphoreGive(h->auth_mutex);
    return err;
}

esp_err_t feishu_api_authorized(claw_im_feishu_api_handle_t h, const char *url,
                                const claw_im_gateway_control_t *control, im_http_handle_t *out)
{
    *out = NULL;
    char *auth = NULL;
    esp_err_t err = feishu_api_get_auth(h, control, &auth);
    if (err == ESP_OK) {
        err = im_http_create(&(im_http_config_t) {
            .url = url, .method = HTTP_METHOD_POST, .control = control
        }, out);
    }
    if (err == ESP_OK) {
        err = im_http_set_header(*out, "Authorization", auth);
    }
    free(auth);
    return err;
}

esp_err_t claw_im_feishu_api_get_endpoint(claw_im_feishu_api_handle_t h, const claw_im_gateway_control_t *parent,
                                          cJSON **out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!h || !h->app_id[0] || !h->secret[0]) {
        return ESP_ERR_INVALID_STATE;
    }
    feishu_api_control_t limit;
    feishu_api_control_init(&limit, h, parent, IM_HTTP_REQUEST_MS);
    cJSON *body = cJSON_CreateObject();
    im_http_handle_t http = NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (body && cJSON_AddStringToObject(body, "AppID", h->app_id) &&
            cJSON_AddStringToObject(body, "AppSecret", h->secret)) {
        err = im_http_create(
        &(im_http_config_t) {
            .url = FEISHU_ENDPOINT_URL, .method = HTTP_METHOD_POST, .control = &limit.control
        },
        &http);
    }
    if (err == ESP_OK) {
        err = im_http_request(http, body, out);
    }
    if (err == ESP_OK) {
        err = feishu_api_check_result(h, http, *out);
    }
    im_http_delete(http);
    cJSON_Delete(body);
    if (err != ESP_OK) {
        cJSON_Delete(*out);
        *out = NULL;
    }
    return err;
}

esp_err_t feishu_api_send_content(claw_im_feishu_api_handle_t h, const char *chat, const char *type,
                                  const cJSON *content, const claw_im_gateway_control_t *control)
{
    char *encoded = cJSON_PrintUnformatted(content);
    cJSON *body = cJSON_CreateObject(), *root = NULL;
    im_http_handle_t http = NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (encoded && body && cJSON_AddStringToObject(body, "receive_id", chat) &&
            cJSON_AddStringToObject(body, "msg_type", type) && cJSON_AddStringToObject(body, "content", encoded)) {
        const char *url = !strncmp(chat, "ou_", 3) ? FEISHU_API_BASE "/im/v1/messages?receive_id_type=open_id"
                          : FEISHU_API_BASE "/im/v1/messages?receive_id_type=chat_id";
        err = feishu_api_authorized(h, url, control, &http);
    }
    free(encoded);
    if (err == ESP_OK) {
        err = im_http_request(http, body, &root);
    }
    esp_err_t protocol = feishu_api_check_result(h, http, root);
    if (err == ESP_OK) {
        err = protocol;
    }
    if (err == ESP_OK) {
        const char *id = cJSON_GetStringValue(
                             cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(root, "data"), "message_id"));
        if (!id || !*id) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    im_http_delete(http);
    cJSON_Delete(body);
    cJSON_Delete(root);
    return err;
}

static bool valid_message(const claw_im_gateway_message_t *m)
{
    return m && m->chat_id && *m->chat_id && strlen(m->chat_id) < CLAW_IM_CHAT_BYTES && m->message && *m->message &&
           strlen(m->message) <= CLAW_IM_TEXT_BYTES;
}

esp_err_t claw_im_feishu_api_send_text(claw_im_feishu_api_handle_t h, const claw_im_gateway_message_t *m)
{
    if (!h || !valid_message(m)) {
        return ESP_ERR_INVALID_ARG;
    }
    feishu_api_control_t limit;
    feishu_api_control_init(&limit, h, m->control, FEISHU_API_SEND_MS);
    size_t length = strlen(m->message);
    for (size_t offset = 0; offset < length;) {
        esp_err_t err = claw_im_gateway_check_control(&limit.control);
        if (err != ESP_OK) {
            return err;
        }
        size_t bytes = length - offset;
        if (bytes > FEISHU_API_CHUNK_BYTES) {
            bytes = claw_utils_utf8_prefix_len(m->message + offset, FEISHU_API_CHUNK_BYTES);
        }
        if (!bytes) {
            return ESP_ERR_INVALID_ARG;
        }
        char *part = strndup(m->message + offset, bytes);
        cJSON *content = cJSON_CreateObject();
        if (!part || !content || !cJSON_AddStringToObject(content, "text", part)) {
            err = ESP_ERR_NO_MEM;
        } else {
            err = feishu_api_send_content(h, m->chat_id, "text", content, &limit.control);
        }
        free(part);
        cJSON_Delete(content);
        if (err != ESP_OK) {
            return err;
        }
        offset += bytes;
    }
    return ESP_OK;
}

static bool approval_button(cJSON *elements, const claw_im_gateway_message_t *m, bool allow)
{
    cJSON *button = cJSON_CreateObject();
    if (!button || !cJSON_AddItemToArray(elements, button)) {
        cJSON_Delete(button);
        return false;
    }
    cJSON *text = cJSON_AddObjectToObject(button, "text");
    cJSON *actions = cJSON_AddArrayToObject(button, "behaviors");
    cJSON *callback = cJSON_CreateObject();
    if (!actions || !callback || !cJSON_AddItemToArray(actions, callback)) {
        cJSON_Delete(callback);
        return false;
    }
    char data[CLAW_IM_APPROVAL_BYTES];
    claw_im_approval_button(m, allow, data);
    cJSON *value = cJSON_AddObjectToObject(callback, "value");
    return text && value && cJSON_AddStringToObject(button, "tag", "button") &&
           cJSON_AddStringToObject(button, "type", allow ? "primary" : "default") &&
           cJSON_AddStringToObject(text, "tag", "plain_text") &&
           cJSON_AddStringToObject(text, "content", allow ? "允许一次" : "拒绝") &&
           cJSON_AddStringToObject(callback, "type", "callback") && cJSON_AddStringToObject(value, "approval", data) &&
           cJSON_AddBoolToObject(value, "direct", !strncmp(m->chat_id, "ou_", 3));
}

esp_err_t claw_im_feishu_api_send_message(claw_im_feishu_api_handle_t h, const claw_im_gateway_message_t *m)
{
    if (!h || !valid_message(m)) {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(m->message) > FEISHU_CARD_MARKDOWN_BYTES) {
        return claw_im_feishu_api_send_text(h, m);
    }
    cJSON *card = cJSON_CreateObject(), *body = NULL, *elements = NULL, *element = NULL;
    esp_err_t err = ESP_ERR_NO_MEM;
    if (card && cJSON_AddStringToObject(card, "schema", "2.0") && (body = cJSON_AddObjectToObject(card, "body")) &&
            (elements = cJSON_AddArrayToObject(body, "elements"))) {
        element = cJSON_CreateObject();
        if (element && cJSON_AddItemToArray(elements, element)) {
            if (m->approval_request) {
                cJSON *text = cJSON_AddObjectToObject(element, "text");
                if (text && cJSON_AddStringToObject(element, "tag", "div") && cJSON_AddStringToObject(text, "tag", "plain_text") &&
                        cJSON_AddStringToObject(text, "content", m->message) &&
                        approval_button(elements, m, true) && approval_button(elements, m, false)) {
                    err = ESP_OK;
                }
            } else if (cJSON_AddStringToObject(element, "tag", "markdown") &&
                       cJSON_AddStringToObject(element, "content", m->message)) {
                err = ESP_OK;
            }
        } else {
            cJSON_Delete(element);
        }
    }
    char *encoded = err == ESP_OK ? cJSON_PrintUnformatted(card) : NULL;
    if (err == ESP_OK && !encoded) {
        err = ESP_ERR_NO_MEM;
    }
    bool too_large = encoded && strlen(encoded) > FEISHU_CARD_CONTENT_BYTES;
    free(encoded);
    if (err == ESP_OK && !too_large) {
        feishu_api_control_t limit;
        feishu_api_control_init(&limit, h, m->control, FEISHU_API_SEND_MS);
        err = feishu_api_send_content(h, m->chat_id, "interactive", card, &limit.control);
    }
    cJSON_Delete(card);
    return too_large ? claw_im_feishu_api_send_text(h, m) : err;
}
