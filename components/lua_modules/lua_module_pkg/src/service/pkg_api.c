/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 */
#include "pkg_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PKG_BEARER_PREFIX       "Bearer "
#define PKG_JSON_CONTENT_TYPE   "application/json"
#define PKG_BUNDLE_CONTENT_TYPE "application/octet-stream"
#define PKG_HTTP_OK_MIN         200
#define PKG_HTTP_OK_MAX         299
#define PKG_HTTP_UNAUTHORIZED   401
#define PKG_HTTP_CONFLICT       409
#define PKG_HTTP_TOO_LARGE      413
#define PKG_HTTP_UNPROCESSABLE  422

#define PKG_SERVER_VERSION_LIMIT "USER_VERSION_LIMIT"
#define PKG_SERVER_ID_TAKEN      "RUNTIME_ID_TAKEN"
#define PKG_SERVER_VERSION_TAKEN "VERSION_EXISTS"

typedef struct {
    const char *data;
    size_t length;
    size_t offset;
} memory_body_t;

void pkg_wipe(void *data, size_t size)
{
    volatile unsigned char *bytes = data;
    while (size--) {
        *bytes++ = 0;
    }
}

static esp_err_t memory_read(void *ctx, void *buffer, size_t capacity, size_t *length)
{
    memory_body_t *body = ctx;
    size_t count = body->length - body->offset < capacity ? body->length - body->offset : capacity;
    memcpy(buffer, body->data + body->offset, count);
    body->offset += count;
    *length = count;
    return ESP_OK;
}

static const char *json_text(const cJSON *json, const char *key)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, key));
    return text ? text : "";
}

esp_err_t pkg_api_call(claw_pkg_handle_t pkg, pkg_job_t *job, const pkg_api_request_t *request,
                       pkg_api_result_t *out)
{
    *out = (pkg_api_result_t) {
        .error = "", .authorized = request->token != NULL
    };
    char url[PKG_URL_SIZE];
    char authorization[sizeof(PKG_BEARER_PREFIX) + CLAW_PKG_TOKEN_MAX_LEN];
    int length = snprintf(url, sizeof(url), "%s%s", pkg->server_url, request->path);
    if (length <= 0 || (size_t)length >= sizeof(url)) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (request->token && (size_t)snprintf(authorization, sizeof(authorization), PKG_BEARER_PREFIX "%s",
                                           request->token) >= sizeof(authorization)) {
        pkg_wipe(authorization, sizeof(authorization));
        return ESP_ERR_INVALID_ARG;
    }
    char *text = request->json ? cJSON_PrintUnformatted(request->json) : NULL;
    if (request->json && !text) {
        pkg_wipe(authorization, sizeof(authorization));
        return ESP_ERR_NO_MEM;
    }
    memory_body_t memory = {.data = text, .length = text ? strlen(text) : 0};
    const claw_pkg_body_t json_body = {.length = memory.length, .read = memory_read, .ctx = &memory};
    const claw_pkg_request_t http = {
        .method = request->method,
        .url = url,
        .authorization = request->token ? authorization : NULL,
        .content_type = text ? PKG_JSON_CONTENT_TYPE : request->body ? PKG_BUNDLE_CONTENT_TYPE : NULL,
        .body = text ? &json_body : request->body,
    };
    char *body = NULL;
    size_t body_length = 0;
    esp_err_t err = pkg_request(pkg, job, &http, PKG_API_MAX_BYTES, &body, &body_length, &out->status);
    pkg_wipe(authorization, sizeof(authorization));
    if (text) {
        pkg_wipe(text, memory.length); // Request bodies may carry the device code.
        cJSON_free(text);
        text = NULL;
    }
    if (err != ESP_OK) {
        return err;
    }
    out->json = body_length ? cJSON_ParseWithLength(body, body_length) : NULL;
    pkg_wipe(body, body_length); // Response bodies may carry a token.
    free(body);
    body = NULL;
    if (!pkg_api_ok(out)) {
        out->error = json_text(out->json, "error");
    } else if (!out->json) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    return ESP_OK;
}

bool pkg_api_ok(const pkg_api_result_t *result)
{
    return result->status >= PKG_HTTP_OK_MIN && result->status <= PKG_HTTP_OK_MAX;
}

void pkg_api_result_free(pkg_api_result_t *result)
{
    cJSON_Delete(result->json);
    result->json = NULL;
    result->error = "";
}

void pkg_api_fail(claw_pkg_handle_t pkg, pkg_outcome_t *outcome, esp_err_t err, const pkg_api_result_t *result)
{
    const char *message = json_text(result->json, "message");
    if (err == ESP_ERR_INVALID_RESPONSE) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "invalid response");
    } else if (err != ESP_OK) {
        pkg_fail_transfer(outcome, err, 0);
    } else if (result->status == PKG_HTTP_UNAUTHORIZED) {
        if (result->authorized) {
            (void)pkg_credential_set(pkg, NULL, NULL, true); // The token expired or was revoked.
        }
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_UNAUTHORIZED, "sign in again");
    } else if (result->status == PKG_HTTP_TOO_LARGE) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_TOO_LARGE, "%s", message[0] ? message : "package too large");
    } else if (result->status == PKG_HTTP_UNPROCESSABLE) {
        const char *reason = json_text(result->json, "reason");
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "%s: %s", reason[0] ? reason : result->error, message);
    } else if (result->status == PKG_HTTP_CONFLICT && !strcmp(result->error, PKG_SERVER_VERSION_LIMIT)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_QUOTA, "%s", message);
    } else if (result->status == PKG_HTTP_CONFLICT && !strcmp(result->error, PKG_SERVER_ID_TAKEN)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_ID_TAKEN, "%s", message);
    } else if (result->status == PKG_HTTP_CONFLICT && !strcmp(result->error, PKG_SERVER_VERSION_TAKEN)) {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_REJECTED, "version already published");
    } else {
        pkg_outcome_fail(outcome, CLAW_PKG_ERR_SERVER, "HTTP %d %s", result->status, result->error);
    }
}
