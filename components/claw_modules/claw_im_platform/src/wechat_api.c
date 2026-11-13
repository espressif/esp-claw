#include "wechat_api_internal.h"
#include "claw_http_policy.h"
#include "claw_json.h"
#include "claw_utils_string.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mbedtls/base64.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static bool stopped(void *ctx)
{
    wechat_api_control_t *c = ctx;
    return (c->owner->stop_requested && c->owner->stop_requested(c->owner->stop_ctx)) ||
           (c->parent && c->parent->stop_requested && c->parent->stop_requested(c->parent->ctx));
}
void wechat_api_control_init(wechat_api_control_t *out, claw_im_wechat_api_handle_t h,
                             const claw_im_gateway_control_t *parent, uint32_t timeout_ms)
{
    out->owner = h;
    out->parent = parent;
    out->control = (claw_im_gateway_control_t){
        .stop_requested = stopped, .ctx = out, .deadline_us = esp_timer_get_time() + (int64_t)timeout_ms * 1000};
    if (parent && parent->deadline_us > 0 && parent->deadline_us < out->control.deadline_us)
        out->control.deadline_us = parent->deadline_us;
}
bool wechat_api_text_valid(const char *text, size_t maximum, bool empty)
{
    if (!text)
        return empty;
    size_t n = strnlen(text, maximum + 1);
    return n <= maximum && (empty || n) && claw_json_utf8_valid(text, n);
}
static bool copy_field(char *out, size_t size, const char *value, const char *fallback)
{
    if (!value || !*value)
        value = fallback;
    if (!value || strnlen(value, size) >= size)
        return false;
    for (const unsigned char *p = (const unsigned char *)value; *p; p++)
        if (*p < 0x21 || *p > 0x7e)
            return false;
    strcpy(out, value);
    return true;
}
static bool base_valid(char *base)
{
    if (strncmp(base, "https://", 8) || !claw_http_url_allowed(base, "*") || strpbrk(base, "?#"))
        return false;
    size_t size = strlen(base);
    while (size > 8 && base[size - 1] == '/')
        base[--size] = 0;
    return size > 8;
}
esp_err_t claw_im_wechat_api_create(const claw_im_wechat_api_config_t *c, claw_im_wechat_api_handle_t *out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!c)
        return ESP_ERR_INVALID_ARG;
    claw_im_wechat_api_handle_t h = calloc(1, sizeof(*h));
    if (!h)
        return ESP_ERR_NO_MEM;
    bool valid = copy_field(h->token, sizeof(h->token), c->token, "") &&
                 copy_field(h->base, sizeof(h->base), c->base_url, CLAW_IM_WECHAT_DEFAULT_BASE) &&
                 base_valid(h->base) &&
                 copy_field(h->cdn, sizeof(h->cdn), c->cdn_base_url, CLAW_IM_WECHAT_DEFAULT_CDN) &&
                 base_valid(h->cdn) && copy_field(h->app, sizeof(h->app), c->app_id, CLAW_IM_WECHAT_DEFAULT_APP) &&
                 copy_field(h->version, sizeof(h->version), c->client_version, CLAW_IM_WECHAT_DEFAULT_VERSION) &&
                 copy_field(h->route, sizeof(h->route), c->route_tag, "");
    if (!valid) {
        claw_im_wechat_api_delete(h);
        return ESP_ERR_INVALID_ARG;
    }
    h->stop_requested = c->stop_requested;
    h->stop_ctx = c->stop_ctx;
    *out = h;
    return ESP_OK;
}
esp_err_t claw_im_wechat_api_delete(claw_im_wechat_api_handle_t h)
{
    if (h) {
        volatile unsigned char *p = (volatile unsigned char *)h;
        for (size_t i = 0; i < sizeof(*h); i++)
            p[i] = 0;
        free(h);
    }
    return ESP_OK;
}
static esp_err_t headers(claw_im_wechat_api_handle_t h, claw_im_wechat_http_handle_t http, bool authenticated)
{
    esp_err_t err = claw_im_wechat_http_set_header(http, "Content-Type", "application/json");
    if (err == ESP_OK)
        err = claw_im_wechat_http_set_header(http, "iLink-App-Id", h->app);
    if (err == ESP_OK)
        err = claw_im_wechat_http_set_header(http, "iLink-App-ClientVersion", h->version);
    if (err == ESP_OK && *h->route)
        err = claw_im_wechat_http_set_header(http, "SKRouteTag", h->route);
    char decimal[16], uin[32];
    size_t used = 0;
    snprintf(decimal, sizeof(decimal), "%" PRIu32, esp_random());
    if (err == ESP_OK &&
        mbedtls_base64_encode((unsigned char *)uin, sizeof(uin), &used, (unsigned char *)decimal, strlen(decimal)))
        err = ESP_FAIL;
    if (err == ESP_OK) {
        uin[used] = 0;
        err = claw_im_wechat_http_set_header(http, "X-WECHAT-UIN", uin);
    }
    if (!authenticated)
        return err;
    if (err == ESP_OK)
        err = claw_im_wechat_http_set_header(http, "AuthorizationType", "ilink_bot_token");
    char *auth = NULL;
    if (err == ESP_OK && !(auth = claw_utils_string_dup_printf("Bearer %s", h->token)))
        err = ESP_ERR_NO_MEM;
    if (err == ESP_OK)
        err = claw_im_wechat_http_set_header(http, "Authorization", auth);
    free(auth);
    return err;
}
static bool success(const cJSON *root)
{
    if (!cJSON_IsObject(root))
        return false;
    const char *keys[] = {"ret", "errcode", "code"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(*keys); i++) {
        unsigned count = 0;
        const cJSON *item = NULL;
        cJSON_ArrayForEach(item, root)
        {
            if (item->string && !strcmp(item->string, keys[i]) &&
                (++count > 1 || !cJSON_IsNumber(item) || item->valuedouble != 0))
                return false;
        }
    }
    return true;
}
esp_err_t wechat_api_add_base(cJSON *root)
{
    cJSON *base = cJSON_AddObjectToObject(root, "base_info");
    return base && cJSON_AddStringToObject(base, "channel_version", "esp-claw-wechat") ? ESP_OK : ESP_ERR_NO_MEM;
}
static esp_err_t request_json(claw_im_wechat_api_handle_t h, const char *url, const char *json, uint32_t timeout_ms,
                              bool long_poll, bool authenticated, const claw_im_gateway_control_t *control, cJSON **out)
{
    *out = NULL;
    if (authenticated && !h->token[0])
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = claw_im_gateway_check_control(control);
    size_t size = json ? strlen(json) : 0;
    if (size > CLAW_IM_WECHAT_HTTP_JSON_BYTES)
        err = ESP_ERR_INVALID_SIZE;
    claw_im_wechat_http_handle_t http = NULL;
    if (err == ESP_OK)
        err = claw_im_wechat_http_create(
            &(claw_im_wechat_http_config_t){.url = url,
                                            .method = json ? HTTP_METHOD_POST : HTTP_METHOD_GET,
                                            .timeout_ms = timeout_ms,
                                            .long_poll = long_poll,
                                            .control = control},
            &http);
    if (err == ESP_OK)
        err = headers(h, http, authenticated);
    claw_im_wechat_http_result_t result = {0};
    if (err == ESP_OK)
        err = claw_im_wechat_http_request(http, json, size, &result);
    if (err == ESP_OK) {
        *out = claw_json_parse_bounded(result.body, result.body_bytes, CLAW_IM_WECHAT_HTTP_JSON_BYTES);
        if (!success(*out))
            err = ESP_ERR_INVALID_RESPONSE;
    }
    if (err != ESP_OK) {
        cJSON_Delete(*out);
        *out = NULL;
    }
    free(result.body);
    free(result.encrypted_param);
    claw_im_wechat_http_delete(http);
    return err;
}
esp_err_t wechat_api_post(claw_im_wechat_api_handle_t h, const char *endpoint, cJSON *body, uint32_t timeout_ms,
                          bool long_poll, const claw_im_gateway_control_t *control, cJSON **out)
{
    *out = NULL;
    if (!h->token[0])
        return ESP_ERR_INVALID_STATE;
    esp_err_t err = claw_im_gateway_check_control(control);
    char *url = NULL, *json = NULL;
    if (err == ESP_OK && !(url = claw_utils_string_dup_printf("%s/%s", h->base, endpoint)))
        err = ESP_ERR_NO_MEM;
    if (err == ESP_OK && !(json = cJSON_PrintUnformatted(body)))
        err = ESP_ERR_NO_MEM;
    if (err == ESP_OK)
        err = request_json(h, url, json, timeout_ms, long_poll, true, control, out);
    free(url);
    free(json);
    return err;
}
#define WECHAT_QR_CODE_BYTES 96
#define WECHAT_QR_BEGIN_MS 5000
#define WECHAT_QR_POLL_MS 35000
static esp_err_t qr_get(claw_im_wechat_api_handle_t h, const char *url, uint32_t timeout_ms,
                        const claw_im_gateway_control_t *parent, cJSON **out)
{
    wechat_api_control_t control;
    wechat_api_control_init(&control, h, parent, timeout_ms);
    return request_json(h, url, NULL, timeout_ms, timeout_ms == WECHAT_QR_POLL_MS, false, &control.control, out);
}
esp_err_t claw_im_wechat_api_get_qrcode(claw_im_wechat_api_handle_t h, const claw_im_gateway_control_t *parent,
                                        cJSON **out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!h)
        return ESP_ERR_INVALID_ARG;
    char *url = claw_utils_string_dup_printf("%s/ilink/bot/get_bot_qrcode?bot_type=3", h->base);
    if (!url)
        return ESP_ERR_NO_MEM;
    esp_err_t err = qr_get(h, url, WECHAT_QR_BEGIN_MS, parent, out);
    free(url);
    return err;
}
esp_err_t claw_im_wechat_api_get_qr_status(claw_im_wechat_api_handle_t h, const char *base, const char *code,
                                           const claw_im_gateway_control_t *parent, cJSON **out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!h || !wechat_api_text_valid(code, WECHAT_QR_CODE_BYTES - 1, false) ||
        (base && strnlen(base, WECHAT_BASE_BYTES) == WECHAT_BASE_BYTES))
        return ESP_ERR_INVALID_ARG;
    char *copy = claw_utils_string_dup(base ? base : h->base);
    if (!copy)
        return ESP_ERR_NO_MEM;
    if (!base_valid(copy)) {
        free(copy);
        return ESP_ERR_INVALID_ARG;
    }
    char *encoded = wechat_api_urlencode(code);
    char *url =
        encoded ? claw_utils_string_dup_printf("%s/ilink/bot/get_qrcode_status?qrcode=%s", copy, encoded) : NULL;
    esp_err_t err = url ? qr_get(h, url, WECHAT_QR_POLL_MS, parent, out) : ESP_ERR_NO_MEM;
    free(url);
    free(encoded);
    free(copy);
    return err;
}
esp_err_t claw_im_wechat_api_poll(claw_im_wechat_api_handle_t h, const char *cursor, uint32_t poll_ms,
                                  const claw_im_gateway_control_t *parent, cJSON **out)
{
    if (!out)
        return ESP_ERR_INVALID_ARG;
    *out = NULL;
    if (!h || !wechat_api_text_valid(cursor, CLAW_IM_WECHAT_CURSOR_BYTES, true))
        return ESP_ERR_INVALID_ARG;
    if (!poll_ms)
        poll_ms = CLAW_IM_WECHAT_POLL_MS;
    if (poll_ms > CLAW_IM_WECHAT_HTTP_MAX_TIMEOUT_MS - 5000)
        return ESP_ERR_INVALID_ARG;
    wechat_api_control_t control;
    wechat_api_control_init(&control, h, parent, poll_ms + 5000);
    cJSON *body = cJSON_CreateObject();
    esp_err_t err =
        body && cJSON_AddStringToObject(body, "get_updates_buf", cursor ? cursor : "") ? ESP_OK : ESP_ERR_NO_MEM;
    if (err == ESP_OK)
        err = wechat_api_add_base(body);
    if (err == ESP_OK)
        err = wechat_api_post(h, "ilink/bot/getupdates", body, poll_ms + 5000, true, &control.control, out);
    cJSON_Delete(body);
    return err;
}
char *wechat_api_urlencode(const char *text)
{
    if (!text || strnlen(text, CLAW_IM_WECHAT_HTTP_URL_BYTES) == CLAW_IM_WECHAT_HTTP_URL_BYTES)
        return NULL;
    size_t size = strlen(text);
    char *out = malloc(size * 3 + 1);
    if (!out)
        return NULL;
    static const char digits[] = "0123456789ABCDEF";
    size_t at = 0;
    for (size_t i = 0; i < size; i++) {
        unsigned char c = text[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ||
            c == '.' || c == '~')
            out[at++] = c;
        else {
            out[at++] = '%';
            out[at++] = digits[c >> 4];
            out[at++] = digits[c & 15];
        }
    }
    out[at] = 0;
    return out;
}
