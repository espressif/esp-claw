/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "mosaico_trial.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "claw_json.h"
#include "claw_utils_string.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_efuse.h"
#include "esp_hmac.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "mbedtls/base64.h"

#define REGION_URL "https://gspe1-ssl.ls.apple.com/pep/gcc"
#define API_CN "https://mosaico-asr.espressif.com.cn/v1"
#define API_INTL "https://as.esp-claw.com/v1"
#define DEVICE_KEY HMAC_KEY1
#define HTTP_TIMEOUT_MS 8000
#define RESPONSE_LIMIT 4096
#define TOKEN_LIMIT 2048
#define MAC_TEXT_SIZE 18
#define HMAC_BYTES 32
#define SIGNATURE_SIZE (4 * ((HMAC_BYTES + 2) / 3) + 1)

static const char *TAG = "mosaico_trial";

typedef struct {
    size_t used;
    bool overflow;
    char data[RESPONSE_LIMIT + 1];
} response_t;

static esp_err_t receive(esp_http_client_event_t *event)
{
    if (event->event_id == HTTP_EVENT_ON_DATA && event->data_len > 0) {
        response_t *body = event->user_data;
        if ((size_t)event->data_len > RESPONSE_LIMIT - body->used) {
            body->overflow = true;
            return ESP_FAIL;
        }
        memcpy(body->data + body->used, event->data, event->data_len);
        body->used += event->data_len;
    }
    return ESP_OK;
}

static esp_err_t request(const char *url, const char *json, response_t *body)
{
    memset(body, 0, sizeof(*body));
    const esp_http_client_config_t config = {
        .url = url, .method = json ? HTTP_METHOD_POST : HTTP_METHOD_GET,
        .timeout_ms = HTTP_TIMEOUT_MS, .disable_auto_redirect = true,
        .crt_bundle_attach = esp_crt_bundle_attach, .event_handler = receive, .user_data = body,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_OK;
    if (json) {
        err = esp_http_client_set_header(client, "Content-Type", "application/json");
        if (err == ESP_OK) {
            err = esp_http_client_set_header(client, "X-Firmware-Version", esp_app_get_description()->version);
        }
        if (err == ESP_OK) {
            err = esp_http_client_set_post_field(client, json, strlen(json));
        }
    }
    if (err == ESP_OK) {
        err = esp_http_client_perform(client);
    }
    int status = esp_http_client_get_status_code(client);
    esp_err_t cleanup = esp_http_client_cleanup(client);
    if (err != ESP_OK) {
        return err;
    }
    if (body->overflow || status != HttpStatus_Ok || !body->used) {
        ESP_LOGW(TAG, "Invalid response from %s (HTTP %d)", url, status);
        return ESP_ERR_INVALID_RESPONSE;
    }
    return cleanup;
}

static const char *region_url(const response_t *region)
{
    const char *code = region->data;
    size_t len = region->used;
    while (len && isspace((unsigned char) * code)) {
        ++code;
        --len;
    }
    while (len && isspace((unsigned char)code[len - 1])) {
        --len;
    }
    if (len != 2 || !isalpha((unsigned char)code[0]) || !isalpha((unsigned char)code[1])) {
        return NULL;
    }
    return !strncasecmp(code, "CN", len) ? API_CN : API_INTL;
}

static esp_err_t post(const char *base, const char *path, const char *device, const char *id,
                      const char *signature, response_t *body, cJSON **reply)
{
    char *url = claw_utils_string_dup_printf("%s%s", base, path);
    cJSON *payload = cJSON_CreateObject();
    bool ok = url && payload && cJSON_AddStringToObject(payload, "device_id", device) &&
              (!id || (cJSON_AddStringToObject(payload, "challenge_id", id) &&
                       cJSON_AddStringToObject(payload, "signature", signature)));
    char *json = ok ? cJSON_PrintUnformatted(payload) : NULL;
    cJSON_Delete(payload);
    payload = NULL;
    esp_err_t err = json ? request(url, json, body) : ESP_ERR_NO_MEM;
    cJSON_free(json);
    json = NULL;
    free(url);
    url = NULL;
    if (err == ESP_OK) {
        *reply = claw_json_parse_bounded(body->data, body->used, RESPONSE_LIMIT);
        if (!*reply) {
            err = ESP_ERR_INVALID_RESPONSE;
        }
    }
    return err;
}

static esp_err_t sign_challenge(const char *id, const char *nonce, const char *device, char *signature)
{
    if (!id || !*id || !nonce || !*nonce || strpbrk(id, "\r\n") || strpbrk(nonce, "\r\n")) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    char *message = claw_utils_string_dup_printf("v1\n%s\n%s\n%s", id, nonce, device);
    if (!message) {
        return ESP_ERR_NO_MEM;
    }
    uint8_t digest[HMAC_BYTES];
    esp_err_t err = esp_hmac_calculate(DEVICE_KEY, message, strlen(message), digest);
    free(message);
    message = NULL;
    if (err != ESP_OK) {
        return err;
    }
    size_t len;
    if (mbedtls_base64_encode((unsigned char *)signature, SIGNATURE_SIZE, &len, digest, sizeof(digest))) {
        return ESP_FAIL;
    }
    // The protocol uses unpadded base64url.
    for (size_t i = 0; i < len; ++i) {
        if (signature[i] == '+') {
            signature[i] = '-';
        } else if (signature[i] == '/') {
            signature[i] = '_';
        } else if (signature[i] == '=') {
            signature[i] = '\0';
        }
    }
    signature[len] = '\0';
    return ESP_OK;
}

static esp_err_t parse_credentials(const char *base, const cJSON *reply, mosaico_trial_credentials_t *out)
{
    const char *token = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(reply, "access_token"));
    double ttl = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(reply, "expires_in"));
    if (!token || !*token || strlen(token) >= TOKEN_LIMIT || !(ttl >= 1 && ttl <= UINT32_MAX) ||
            ttl != (uint32_t)ttl) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    for (const unsigned char *p = (const unsigned char *)token; *p; ++p) {
        if (*p <= ' ' || *p >= 127) {
            return ESP_ERR_INVALID_RESPONSE;
        }
    }
    char *copy = strdup(token);
    if (!copy) {
        return ESP_ERR_NO_MEM;
    }
    *out = (mosaico_trial_credentials_t) {
        .base_url = base, .token = copy, .lifetime_s = (uint32_t)ttl
    };
    return ESP_OK;
}

esp_err_t mosaico_trial_fetch(mosaico_trial_credentials_t *out)
{
    if (!out) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = (mosaico_trial_credentials_t) {
        0
    };
    const esp_efuse_block_t block = EFUSE_BLK_KEY0 + DEVICE_KEY;
    if (esp_efuse_get_key_purpose(block) != ESP_EFUSE_KEY_PURPOSE_HMAC_UP ||
            (!esp_efuse_get_key_dis_read(block) && esp_efuse_block_is_empty(block))) {
        ESP_LOGW(TAG, "Trial unavailable: eFuse key 1 must be provisioned for HMAC_UP");
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t mac[6];
    esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (err != ESP_OK) {
        return err;
    }
    char device[MAC_TEXT_SIZE];
    snprintf(device, sizeof(device), MACSTR, MAC2STR(mac));
    response_t *body = malloc(sizeof(*body));
    if (!body) {
        return ESP_ERR_NO_MEM;
    }
    cJSON *challenge = NULL, *reply = NULL;
    err = request(REGION_URL, NULL, body);
    const char *base = err == ESP_OK ? region_url(body) : NULL;
    if (err == ESP_OK) {
        err = base ? post(base, "/device/challenge", device, NULL, NULL, body, &challenge) : ESP_ERR_INVALID_RESPONSE;
    }
    if (err == ESP_OK) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(challenge, "challenge_id"));
        const char *nonce = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(challenge, "nonce"));
        char signature[SIGNATURE_SIZE];
        err = sign_challenge(id, nonce, device, signature);
        if (err == ESP_OK) {
            err = post(base, "/device/token", device, id, signature, body, &reply);
        }
    }
    if (err == ESP_OK) {
        err = parse_credentials(base, reply, out);
    }
    cJSON_Delete(reply);
    reply = NULL;
    cJSON_Delete(challenge);
    challenge = NULL;
    free(body);
    body = NULL;
    return err;
}
